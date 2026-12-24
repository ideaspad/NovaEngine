import copy
import io
import json
import os
from contextlib import redirect_stderr, redirect_stdout
from hashlib import sha256
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True

_HERE = Path(__file__).resolve().parent
if str(_HERE) not in sys.path:
    sys.path.insert(0, str(_HERE))

import verify_inputs as check


def _create_junction(link_path: Path, target_path: Path) -> bool:
    if os.name == "nt":
        proc = subprocess.run(
            ["cmd", "/c", "mklink", "/J", str(link_path), str(target_path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            shell=False,
            timeout=15,
        )
        return proc.returncode == 0
    try:
        os.symlink(target_path, link_path, target_is_directory=True)
        return True
    except OSError:
        return False


class FrozenInputs(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.base, self.integration, self.review = (root / name for name in ("base", "integration", "review"))
        self.source = {"tests/diagnostics/verify.py": sha256(b"F:/ninja-win").hexdigest()}
        self.relocated = {"tests/diagnostics/verify.py": sha256(b"F:/tools").hexdigest()}
        rev = sha256(json.dumps(self.relocated, sort_keys=True).encode()).hexdigest()
        self.inputs = dict(source=self.source, relocated=self.relocated, revision=rev,
                           paths={"tests/diagnostics/verify.py": {"F:/ninja-win": "F:/tools"}})
        (self.review / "s/ge/tests/diagnostics").mkdir(parents=True)
        (self.review / "s/ge/tests/diagnostics/verify.py").write_bytes(b"F:/tools")
        self.save(self.review / "inputs.json", self.inputs)
        self.save(self.review / "plan.json", dict(revision=rev, batch_id="case"))
        for folder in (self.base, self.integration):
            (folder / "src/tests/diagnostics").mkdir(parents=True)
            (folder / "src/tests/diagnostics/verify.py").write_bytes(b"F:/ninja-win")
            self.report = dict(ok=True, evidence_errors=[],
                               source_tree=dict(file_count=1, post_run_clean=True, post_run_drift=[],
                                                combined_sha256=check.CLEAN["combined_tree_sha256"](self.source)),
                               runtime2d_integration=dict(enabled=folder == self.integration, skip_chrome=False,
                                                          status="pass"))
            self.save(folder / "clean_build_report.json", self.report)

    def save(self, path, value):
        path.write_text(json.dumps(value), encoding="utf-8")

    def compare(self):
        return check.compare(self.base, self.integration, self.review)

    def test_relocation_is_not_source_drift(self):
        self.assertEqual(self.compare()["relocated_files"], ["tests/diagnostics/verify.py"])

    def test_rejects_diagnostic_or_failed_run(self):
        self.report["runtime2d_integration"]["skip_chrome"] = True
        self.save(self.integration / "clean_build_report.json", self.report)
        self.assertRaisesRegex(ValueError, "mode", self.compare)
        self.report["runtime2d_integration"]["skip_chrome"] = False
        self.report["ok"] = False
        self.save(self.integration / "clean_build_report.json", self.report)
        self.assertRaisesRegex(ValueError, "failed", self.compare)

    def test_rechecks_content_even_if_reports_match(self):
        for path in (self.base / "src/tests/diagnostics/verify.py", self.integration / "src/tests/diagnostics/verify.py",
                     self.review / "s/ge/tests/diagnostics/verify.py"):
            with self.subTest(path=path):
                before = path.read_bytes()
                path.write_bytes(b"changed")
                self.assertRaisesRegex(ValueError, "changed", self.compare)
                path.write_bytes(before)

    def test_rejects_other_source_and_wrong_relocation(self):
        self.save(self.review / "inputs.json", dict(self.inputs, source=self.relocated))
        self.assertRaisesRegex(ValueError, "different source", self.compare)
        self.save(self.review / "inputs.json", dict(self.inputs, paths={}))
        self.assertRaisesRegex(ValueError, "unreported", self.compare)
        self.inputs["paths"]["tests/diagnostics/verify.py"]["F:/ninja-win"] = "Z:/different"
        self.save(self.review / "inputs.json", self.inputs)
        self.assertRaisesRegex(ValueError, "does not explain", self.compare)

    def test_rejects_non_tool_substitutions(self):
        for old, new in (("ninja-win", "F:/tools"), ("F:/ninja-win", "relative"),
                         ("F:/ninja-win", "F:/tools\\npass")):
            with self.subTest(old=old, new=new):
                self.inputs["paths"]["tests/diagnostics/verify.py"] = {old: new}
                self.save(self.review / "inputs.json", self.inputs)
                self.assertRaisesRegex(ValueError, "unexpected tool", self.compare)

    def _base_report(self):
        return json.loads((self.base / "clean_build_report.json").read_text(encoding="utf-8"))

    def _integration_report(self):
        return json.loads((self.integration / "clean_build_report.json").read_text(encoding="utf-8"))

    def _plan(self):
        return json.loads((self.review / "plan.json").read_text(encoding="utf-8"))

    def test_strict_json_rejects_nan_infinity_duplicates_nul_and_non_object(self):
        targets = (
            ("base_report", self.base / "clean_build_report.json", self._base_report()),
            ("integration_report", self.integration / "clean_build_report.json", self._integration_report()),
            ("inputs", self.review / "inputs.json", copy.deepcopy(self.inputs)),
            ("plan", self.review / "plan.json", self._plan()),
        )
        for label, path, original in targets:
            body = json.dumps(original)[1:-1]
            dup_key = next(iter(original))
            dup_val = json.dumps(original[dup_key])
            bad_payloads = [
                '{"extra": NaN, ' + body + '}',
                '{"extra": Infinity, ' + body + '}',
                '{"extra": -Infinity, ' + body + '}',
                '{' + f'{json.dumps(dup_key)}: {dup_val}, ' + body + '}',
                '{"bad\\u0000key": 1, ' + body + '}',
                json.dumps(original) + "\x00",
                "[]",
                "null",
                "123",
                '"ok"',
            ]
            for idx, raw in enumerate(bad_payloads):
                with self.subTest(target=label, case=idx):
                    path.write_text(raw, encoding="utf-8")
                    with self.assertRaises(ValueError):
                        self.compare()
            with self.subTest(target=label, case="invalid_utf8"):
                path.write_bytes(b"\xff\xfe\x00")
                with self.assertRaises(ValueError):
                    self.compare()
            self.save(path, original)

    def test_path_traversal_symlink_junction_and_nul_guards(self):
        # NUL bytes in top-level arguments
        with self.assertRaises(ValueError):
            check.compare(Path(str(self.base) + "\x00"), self.integration, self.review)
        with self.assertRaises(ValueError):
            check.compare(self.base, Path(str(self.integration) + "\x00"), self.review)
        with self.assertRaises(ValueError):
            check.compare(self.base, self.integration, Path(str(self.review) + "\x00"))
        # Distinct directories required
        with self.assertRaises(ValueError):
            check.compare(self.base, self.base, self.review)
        with self.assertRaises(ValueError):
            check.compare(self.base, self.integration, self.base)

        # Symlink guards on JSON reports and source files
        orig_is_symlink = Path.is_symlink
        for target in (
            self.base / "clean_build_report.json",
            self.integration / "clean_build_report.json",
            self.review / "inputs.json",
            self.review / "plan.json",
            self.base / "src/tests/diagnostics/verify.py",
            self.integration / "src/tests/diagnostics/verify.py",
            self.review / "s/ge/tests/diagnostics/verify.py",
        ):
            with self.subTest(symlink_target=target):
                with mock.patch.object(Path, "is_symlink", lambda self, t=target: self == t or orig_is_symlink(self)):
                    with self.assertRaises(ValueError):
                        self.compare()

        # Real NTFS junction / directory symlink redirecting source tree or nested subdir
        with tempfile.TemporaryDirectory() as ext:
            ext_root = Path(ext)
            outside_src = ext_root / "outside_src"
            (outside_src / "tests/diagnostics").mkdir(parents=True)
            (outside_src / "tests/diagnostics/verify.py").write_bytes(b"F:/ninja-win")

            # 1) base/src replaced with a junction to outside_src
            junc_base = ext_root / "junc_base"
            junc_base.mkdir()
            self.save(junc_base / "clean_build_report.json", self._base_report())
            self.assertTrue(_create_junction(junc_base / "src", outside_src))
            with self.assertRaises(ValueError):
                check.compare(junc_base, self.integration, self.review)

            # 2) Nested directory inside src replaced with a junction
            nested_base = ext_root / "nested_base"
            (nested_base / "src/tests").mkdir(parents=True)
            self.save(nested_base / "clean_build_report.json", self._base_report())
            outside_diag = ext_root / "outside_diag"
            outside_diag.mkdir()
            (outside_diag / "verify.py").write_bytes(b"F:/ninja-win")
            self.assertTrue(_create_junction(nested_base / "src/tests/diagnostics", outside_diag))
            with self.assertRaises(ValueError):
                check.compare(nested_base, self.integration, self.review)

            # 3) review/s/ge replaced with a junction
            outside_ge = ext_root / "outside_ge"
            (outside_ge / "tests/diagnostics").mkdir(parents=True)
            (outside_ge / "tests/diagnostics/verify.py").write_bytes(b"F:/tools")
            junc_review = ext_root / "junc_review"
            (junc_review / "s").mkdir(parents=True)
            self.save(junc_review / "inputs.json", self.inputs)
            self.save(junc_review / "plan.json", self._plan())
            self.assertTrue(_create_junction(junc_review / "s/ge", outside_ge))
            with self.assertRaises(ValueError):
                check.compare(self.base, self.integration, junc_review)

            # 4) review root itself is a junction
            junc_review_root = ext_root / "review_link"
            self.assertTrue(_create_junction(junc_review_root, self.review))
            with self.assertRaises(ValueError):
                check.compare(self.base, self.integration, junc_review_root)

        # Path traversal / backslash / absolute / NUL keys inside inputs.json
        for bad_key in ("../escape.py", "/abs/path.py", "tests\\diagnostics\\verify.py", "tests/diagnostics/verify.py\x00"):
            with self.subTest(bad_key=bad_key):
                bad_inputs = copy.deepcopy(self.inputs)
                bad_inputs["paths"] = {bad_key: {"F:/ninja-win": "F:/tools"}}
                self.save(self.review / "inputs.json", bad_inputs)
                with self.assertRaises(ValueError):
                    self.compare()
        self.save(self.review / "inputs.json", self.inputs)

    def test_honest_blocked_untested_retired_and_step_guards(self):
        # Honest passing additions on base (status="not_requested", passing steps & junit)
        base_ok = self._base_report()
        base_ok["runtime2d_integration"] = dict(enabled=False, status="not_requested")
        base_ok["steps"] = [dict(name="check_docs", status="pass"), dict(name="wasm-2d", status="pass")]
        base_ok["junit"] = {"wasm-2d": dict(ok=True, passed=30, failed=0, errors=0, skipped=0)}
        self.save(self.base / "clean_build_report.json", base_ok)
        self.assertEqual(self.compare()["relocated_files"], ["tests/diagnostics/verify.py"])

        # Dishonest / blocked / untested / retired fields in clean_build_report.json
        bad_report_mutations = [
            dict(status="BLOCKED"),
            dict(status="UNTESTED"),
            dict(status="FAIL"),
            dict(status="diagnostic"),
            dict(result="FAIL"),
            dict(result="BLOCKED"),
            dict(scope="backend-archive-only"),
            dict(scope="inventory_only"),
            dict(scope="diagnostic"),
            dict(blocked=True),
            dict(blockers=["missing chrome"]),
            dict(skipped=["wasm-2d"]),
            dict(untested=True),
            dict(failures=1),
            dict(mock=True),
            dict(simulated=True),
            dict(extrapolated=True),
            dict(physicalDeviceExecuted=True),
            dict(native={}),
            dict(desktop={}),
            dict(vulkan={}),
            {"windows-x64-mingw": {}},
            dict(steps=[dict(name="wasm-2d", status="fail")]),
            dict(steps=[dict(name="wasm-2d", status="blocked")]),
            dict(steps=[dict(name="wasm-2d", status="pass", error="masked error")]),
            dict(junit={"wasm-2d": dict(ok=False, passed=29, failed=1, errors=0, skipped=0)}),
            dict(junit={"wasm-2d": dict(ok=True, passed=30, failed=0, errors=0, skipped=1)}),
            dict(junit={"wasm-2d": dict(ok=True, passed=30, failed=False, errors=0, skipped=0)}),
            dict(junit={"wasm-2d": dict(ok=True, passed=0, failed=0, errors=0, skipped=0)}),
            dict(android_ndk=dict(enabled=True, status="fail")),
            dict(android_ndk=dict(enabled=False, status="blocked")),
            dict(android_ndk=dict(enabled=1, status="pass")),
        ]
        for idx, changes in enumerate(bad_report_mutations):
            with self.subTest(base_mutation=idx, changes=changes):
                self.save(self.base / "clean_build_report.json", base_ok | changes)
                with self.assertRaises(ValueError):
                    self.compare()
        # Base run with non-passing runtime2d_integration status
        for bad_rt_status in ("fail", "blocked", "diagnostic", "untested", "skipped"):
            with self.subTest(base_rt_status=bad_rt_status):
                bad = copy.deepcopy(base_ok)
                bad["runtime2d_integration"]["status"] = bad_rt_status
                self.save(self.base / "clean_build_report.json", bad)
                with self.assertRaises(ValueError):
                    self.compare()
        self.save(self.base / "clean_build_report.json", base_ok)

        # Integration run with hidden validation_errors / non-PASS wasm_tests or wasm_webgl2_gpu
        integ_ok = self._integration_report()
        for rt_changes in (
            dict(validation_errors=["header isolation failed"]),
            dict(wasm_tests="FAIL"),
            dict(wasm_webgl2_gpu="SKIPPED"),
            dict(wasm_webgl2_gpu="BLOCKED"),
        ):
            with self.subTest(integ_rt_changes=rt_changes):
                bad = copy.deepcopy(integ_ok)
                bad["runtime2d_integration"].update(rt_changes)
                self.save(self.integration / "clean_build_report.json", bad)
                with self.assertRaises(ValueError):
                    self.compare()
        self.save(self.integration / "clean_build_report.json", integ_ok)

        # Dishonest / blocked / untested / retired fields in inputs.json and plan.json
        bad_review_mutations = [
            dict(status="BLOCKED"),
            dict(status="UNTESTED"),
            dict(result="FAIL"),
            dict(scope="inventory_only"),
            dict(blocked=True),
            dict(blockers=["missing hardware"]),
            dict(skipped=["p24"]),
            dict(untested=True),
            dict(mock=True),
            dict(extrapolated=True),
            dict(physicalDeviceExecuted=True),
            dict(native={}),
            dict(vulkan={}),
            dict(desktop={}),
            {"windows-x64-mingw": {}},
        ]
        for doc_name, path, orig in (
            ("inputs.json", self.review / "inputs.json", copy.deepcopy(self.inputs)),
            ("plan.json", self.review / "plan.json", self._plan()),
        ):
            for idx, changes in enumerate(bad_review_mutations):
                with self.subTest(doc=doc_name, case=idx, changes=changes):
                    self.save(path, orig | changes)
                    with self.assertRaises(ValueError):
                        self.compare()
            self.save(path, orig)

    def test_type_confusion_bool_as_int_and_schema_guards(self):
        # bool-as-int and float-as-int in clean_build_report.json
        base_ok = self._base_report()
        for idx, mutate in enumerate((
            lambda d: d["source_tree"].update(file_count=True),
            lambda d: d["source_tree"].update(file_count=1.0),
            lambda d: d["source_tree"].update(post_run_clean=1),
            lambda d: d["source_tree"].update(post_run_drift={}),
            lambda d: d["source_tree"].update(combined_sha256=d["source_tree"]["combined_sha256"].upper()),
            lambda d: d.update(ok=1),
            lambda d: d.update(evidence_errors={}),
            lambda d: d.update(source_tree=[]),
            lambda d: d.update(runtime2d_integration=[]),
        )):
            with self.subTest(report_case=idx):
                bad = copy.deepcopy(base_ok)
                mutate(bad)
                self.save(self.base / "clean_build_report.json", bad)
                with self.assertRaises(ValueError):
                    self.compare()
        self.save(self.base / "clean_build_report.json", base_ok)

        # Non-bool chrome argument to clean_inputs
        with self.assertRaises(ValueError):
            check.clean_inputs(self.base, 0)
        with self.assertRaises(ValueError):
            check.clean_inputs(self.integration, 1)

        # Malformed types in inputs.json and plan.json
        for idx, mutate in enumerate((
            lambda d: d.update(paths=[]),
            lambda d: d["paths"].update({"tests/diagnostics/verify.py": {}}),
            lambda d: d["paths"].update({"tests/diagnostics/verify.py": ["F:/ninja-win"]}),
            lambda d: d.update(source=[]),
            lambda d: d.update(relocated=[]),
            lambda d: d.update(revision="not-a-sha256"),
        )):
            with self.subTest(inputs_case=idx):
                bad = copy.deepcopy(self.inputs)
                mutate(bad)
                self.save(self.review / "inputs.json", bad)
                with self.assertRaises(ValueError):
                    self.compare()
        self.save(self.review / "inputs.json", self.inputs)

        plan_ok = self._plan()
        for bad_batch_id in ("", "   ", "bad\nid", "bad\x00id", 123, True):
            with self.subTest(batch_id=bad_batch_id):
                self.save(self.review / "plan.json", plan_ok | dict(batch_id=bad_batch_id))
                with self.assertRaises(ValueError):
                    self.compare()
        self.save(self.review / "plan.json", plan_ok)

    def test_relocation_target_hardening_and_consistency(self):
        # Traversal, UNC, control chars, NUL, whitespace padding, and no-op relocation
        bad_targets = (
            "F:/tools/../evil",
            "F:/tools/..",
            "//server/share/tools",
            "F:/tools\x00",
            "F:/tools\r",
            "F:/tools\t",
            'F:/tools"x',
            " F:/tools ",
            "F:/ninja-win",
        )
        for new in bad_targets:
            with self.subTest(new=new):
                bad = copy.deepcopy(self.inputs)
                bad["paths"]["tests/diagnostics/verify.py"] = {"F:/ninja-win": new}
                self.save(self.review / "inputs.json", bad)
                with self.assertRaises(ValueError):
                    self.compare()

        # Inconsistent tool destination across two relocatable files
        for folder in (self.base, self.integration):
            (folder / "src/tests/bundle").mkdir(parents=True)
            (folder / "src/tests/bundle/verify.py").write_bytes(b"F:/ninja-win")
            src_hashes = {
                "tests/bundle/verify.py": sha256(b"F:/ninja-win").hexdigest(),
                "tests/diagnostics/verify.py": sha256(b"F:/ninja-win").hexdigest(),
            }
            rep = json.loads((folder / "clean_build_report.json").read_text(encoding="utf-8"))
            rep["source_tree"]["file_count"] = 2
            rep["source_tree"]["combined_sha256"] = check.CLEAN["combined_tree_sha256"](src_hashes)
            self.save(folder / "clean_build_report.json", rep)
        (self.review / "s/ge/tests/bundle").mkdir(parents=True)
        (self.review / "s/ge/tests/bundle/verify.py").write_bytes(b"F:/other_tools")
        rel_hashes = {
            "tests/bundle/verify.py": sha256(b"F:/other_tools").hexdigest(),
            "tests/diagnostics/verify.py": sha256(b"F:/tools").hexdigest(),
        }
        rev = sha256(json.dumps(rel_hashes, sort_keys=True).encode()).hexdigest()
        inconsistent_inputs = dict(
            source=src_hashes,
            relocated=rel_hashes,
            revision=rev,
            paths={
                "tests/bundle/verify.py": {"F:/ninja-win": "F:/other_tools"},
                "tests/diagnostics/verify.py": {"F:/ninja-win": "F:/tools"},
            },
        )
        self.save(self.review / "inputs.json", inconsistent_inputs)
        self.save(self.review / "plan.json", dict(revision=rev, batch_id="case"))
        with self.assertRaisesRegex(ValueError, "unexpected tool"):
            self.compare()

        # Align both files to the same relocated destination -> passes
        (self.review / "s/ge/tests/bundle/verify.py").write_bytes(b"F:/tools")
        rel_hashes["tests/bundle/verify.py"] = sha256(b"F:/tools").hexdigest()
        rev2 = sha256(json.dumps(rel_hashes, sort_keys=True).encode()).hexdigest()
        consistent_inputs = dict(
            source=src_hashes,
            relocated=rel_hashes,
            revision=rev2,
            paths={
                "tests/bundle/verify.py": {"F:/ninja-win": "F:/tools"},
                "tests/diagnostics/verify.py": {"F:/ninja-win": "F:/tools"},
            },
        )
        self.save(self.review / "inputs.json", consistent_inputs)
        self.save(self.review / "plan.json", dict(revision=rev2, batch_id="case"))
        self.assertEqual(
            self.compare()["relocated_files"],
            ["tests/bundle/verify.py", "tests/diagnostics/verify.py"],
        )

        # Non-relocatable file modified even if declared in inputs["paths"] -> rejected
        for folder in (self.base, self.integration):
            (folder / "src/tests/other").mkdir(parents=True)
            (folder / "src/tests/other/verify.py").write_bytes(b"F:/ninja-win")
            src_hashes["tests/other/verify.py"] = sha256(b"F:/ninja-win").hexdigest()
            rep = json.loads((folder / "clean_build_report.json").read_text(encoding="utf-8"))
            rep["source_tree"]["file_count"] = 3
            rep["source_tree"]["combined_sha256"] = check.CLEAN["combined_tree_sha256"](src_hashes)
            self.save(folder / "clean_build_report.json", rep)
        (self.review / "s/ge/tests/other").mkdir(parents=True)
        (self.review / "s/ge/tests/other/verify.py").write_bytes(b"F:/tools")
        rel_hashes["tests/other/verify.py"] = sha256(b"F:/tools").hexdigest()
        rev3 = sha256(json.dumps(rel_hashes, sort_keys=True).encode()).hexdigest()
        bad_target_inputs = dict(
            source=src_hashes,
            relocated=rel_hashes,
            revision=rev3,
            paths={
                "tests/bundle/verify.py": {"F:/ninja-win": "F:/tools"},
                "tests/diagnostics/verify.py": {"F:/ninja-win": "F:/tools"},
                "tests/other/verify.py": {"F:/ninja-win": "F:/tools"},
            },
        )
        self.save(self.review / "inputs.json", bad_target_inputs)
        self.save(self.review / "plan.json", dict(revision=rev3, batch_id="case"))
        with self.assertRaisesRegex(ValueError, "unexpected relocation target"):
            self.compare()

        # Valid backslash tool literal relocation passes
        (self.review / "s/ge/tests/other/verify.py").write_bytes(b"F:/ninja-win")
        for folder in (self.base, self.integration):
            (folder / "src/tests/diagnostics/verify.py").write_bytes(b"F:\\ninja-win")
            src_hashes["tests/diagnostics/verify.py"] = sha256(b"F:\\ninja-win").hexdigest()
            rep = json.loads((folder / "clean_build_report.json").read_text(encoding="utf-8"))
            rep["source_tree"]["combined_sha256"] = check.CLEAN["combined_tree_sha256"](src_hashes)
            self.save(folder / "clean_build_report.json", rep)
        rel_hashes["tests/other/verify.py"] = sha256(b"F:/ninja-win").hexdigest()
        rev4 = sha256(json.dumps(rel_hashes, sort_keys=True).encode()).hexdigest()
        backslash_inputs = dict(
            source=src_hashes,
            relocated=rel_hashes,
            revision=rev4,
            paths={
                "tests/bundle/verify.py": {"F:/ninja-win": "F:/tools"},
                "tests/diagnostics/verify.py": {"F:\\ninja-win": "F:/tools"},
            },
        )
        self.save(self.review / "inputs.json", backslash_inputs)
        self.save(self.review / "plan.json", dict(revision=rev4, batch_id="case"))
        self.assertEqual(
            self.compare()["relocated_files"],
            ["tests/bundle/verify.py", "tests/diagnostics/verify.py"],
        )

    def test_cli_main_never_masks_failures_and_does_not_inflate_result(self):
        self.assertTrue(sys.dont_write_bytecode)
        stdout_buf, stderr_buf = io.StringIO(), io.StringIO()
        with redirect_stdout(stdout_buf), redirect_stderr(stderr_buf):
            rc = check.main([str(self.base), str(self.integration), str(self.review)])
        self.assertEqual(rc, 0)
        self.assertEqual(stderr_buf.getvalue(), "")
        parsed = json.loads(stdout_buf.getvalue())
        self.assertEqual(
            set(parsed),
            {"source_sha256", "file_count", "relocated_files", "revision", "batch_id"},
        )
        self.assertNotIn("product_release_gate", parsed)
        self.assertNotIn("release_ready", parsed)

        # Blocked report must fail CLI with non-zero exit code and stderr diagnostic
        bad = self._integration_report()
        bad["blocked"] = True
        self.save(self.integration / "clean_build_report.json", bad)
        stdout_buf, stderr_buf = io.StringIO(), io.StringIO()
        with redirect_stdout(stdout_buf), redirect_stderr(stderr_buf):
            rc = check.main([str(self.base), str(self.integration), str(self.review)])
        self.assertEqual(rc, 1)
        self.assertEqual(stdout_buf.getvalue(), "")
        self.assertIn("input comparison failed:", stderr_buf.getvalue())
