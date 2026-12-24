"""Regression tests for the wasm32 hot-reload stress verifier."""
import sys

sys.dont_write_bytecode = True

import hashlib
import json
import os
from pathlib import Path
import runpy
import tempfile
import unittest
from unittest.mock import patch


HERE = Path(__file__).resolve().parent
verifier = runpy.run_path(str(HERE / "verify.py"))
METRIC = (
    "METRIC target=wasm32 w1_bytes=8068 w50_bytes=8068 wmax_bytes=8068 steady_bytes=3796 "
    "global_peak_bytes=8625 wasm_linear_w1=33554432 wasm_linear_w50=33554432 "
    "wasm_linear_max=33554432 elapsed_ms=1844.910"
)
VALID_TRACE_LINES = [
    "PASS PRECHECK classdb_parity=3 graph_negatives=2",
    "PASS CORE26_CONTRACT bad_tables=6 ver_mismatch=3 interrupted=4 retry_publish_once=1 only_new_active=1 dup_subs=0 leaks=0",
    "PASS R67_HARDENING epochs=2 corrupt_graphs=5 boundaries=13 oom_sweep=12 dev_ring=16 diag_rebind=1 leaks=0",
    "PASS CYCLE_CHECKPOINT c=1 ver=4 tick=4 scores=94,45,78,33 ctx_live=2 ctx_peak=4 w_le_w1=1 steady_eq=1",
    "PASS CYCLE_CHECKPOINT c=10 ver=31 tick=40 scores=850,275,600,330 ctx_live=2 ctx_peak=4 w_le_w1=1 steady_eq=1",
    "PASS CYCLE_CHECKPOINT c=25 ver=76 tick=100 scores=2110,650,1470,825 ctx_live=2 ctx_peak=4 w_le_w1=1 steady_eq=1",
    "PASS CYCLE_CHECKPOINT c=50 ver=151 tick=200 scores=4210,1275,2920,1650 ctx_live=2 ctx_peak=4 w_le_w1=1 steady_eq=1",
    "PASS TORTURE_50 cycles=50 commits=150 syntax_rb=50 type_rb=50 sig_rb=26 policy_rb=26 cancel_rb=11 panic_rb=150 drain_rej=50 tick_rej=100",
    "PASS DIGEST sha256=d5aa30a7574aef4d6d058a6ebad203e8ea3f126ac28787b09cb2501493d2515a",
    "PASS BOUNDED_PEAK w50_le_w1=1 max_le_w1=1 steady_eq=1 peak_live_ctx=4 created_ctx=501 destroyed_ctx=501 end_live_ctx=0 leaked_ctx=0",
    "SUMMARY checks=4500 active=0 bytes=0 leaked_ctx=0 clean=1",
]
VALID_OUTPUT = "\n".join([*VALID_TRACE_LINES, METRIC])
VALID_OUTPUT_REPEAT = "\n".join([*VALID_TRACE_LINES, METRIC.replace("1844.910", "1902.125")])
VALID_MAP_CONTENT = (
    "0x0000 libnova_das_full.a(simulate.o)\n"
    "0x0100 compileDaScript\n"
    "0x0200 core/libnova_script_reload.a(reload_session.o)\n"
    "0x0300 bridge.o\n"
)


def _prepare_mock_build(
    tmp: str,
    *,
    symbols: str = "00000000 T main\n",
    imports: str = '[{"module":"env","name":"memory","kind":"memory"}]',
    map_text: str = VALID_MAP_CONTENT,
    node_ver: str = "v26.8.1",
):
    out_root = Path(tmp) / "out"
    build = verifier["Build"](out_root)
    (build.out / "compiler.log").write_text("emcc 3.1.41\n", encoding="utf-8")
    (build.out / "stress_hot_reload.wasm").write_bytes(b"\x00asm\x01\x00\x00\x00")
    (build.out / "stress_hot_reload.map").write_text(map_text, encoding="utf-8")
    fake_hashes = {
        "libnova_das_full.a": "a" * 64,
        "libnova_das_uriparser.a": "b" * 64,
    }
    build.libraries = dict(fake_hashes)

    def fake_run(name, *args, cwd=None):
        if name == "consumer-symbols":
            return symbols
        if name == "node":
            return node_ver
        if name == "imports":
            return imports
        raise AssertionError(f"unexpected build.run call: {name}")

    return build, fake_hashes, fake_run


class HotReloadVerifierTests(unittest.TestCase):
    def test_output_follows_checkout_boundary(self):
        guard = verifier["ensure_outside_repo"]
        with tempfile.TemporaryDirectory() as tmp:
            for git_as_dir in (False, True):
                root = Path(tmp) / ("repo_dir" if git_as_dir else "repo_worktree")
                root.mkdir()
                if git_as_dir:
                    (root / ".git").mkdir()
                else:
                    (root / ".git").touch()  # Git worktrees also use files.
                for project in (root, root / "GameEngine"):
                    with self.subTest(project=project, git_as_dir=git_as_dir), patch.dict(
                        guard.__globals__, ROOT=project
                    ):
                        guard(root.parent / "output")
                        with self.assertRaises(RuntimeError):
                            guard(root)
                        with self.assertRaises(RuntimeError):
                            guard(root / "cache")
                        with self.assertRaises(RuntimeError):
                            guard(project / "build")
                        with self.assertRaises(RuntimeError):
                            guard(root.parent / "output" / ".." / root.name / "escaped")

    def test_vendor_lock_checks_entire_batch_and_local_archives(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            pins = {}
            for rel, key in (
                ("native/nova_daslang_host.exe", "daslangHostSha256"),
                ("wasm/libnova_das_nano.a", "libNanoWasmSha256"),
                ("restore/libnova_das_isolated_oz.a", "libIsolatedOzWasmSha256"),
                ("restore/libnova_das_full.a", "libFullWasmSha256"),
                ("restore/libnova_das_uriparser.a", "libUriparserWasmSha256"),
            ):
                path = root / rel
                path.parent.mkdir(exist_ok=True)
                path.write_bytes(key.encode())
                pins[key] = hashlib.sha256(path.read_bytes()).hexdigest()
            lock = root / "artifacts.json"
            lock.write_text(json.dumps(pins), encoding="utf-8")
            build_type = verifier["Build"]
            with patch.dict(build_type.__init__.__globals__, DAS_CACHE=root), patch.dict(
                os.environ, NOVA_VENDOR_LOCK=str(lock), NOVA_RESTORE_CACHE_DIR=str(root / "restore")
            ):
                build = build_type(root / "out")
                for path in build.archives:
                    path.write_bytes((root / "restore" / path.name).read_bytes())
                self.assertEqual(build.archive_hashes(), {
                    "libnova_das_full.a": pins["libFullWasmSha256"],
                    "libnova_das_uriparser.a": pins["libUriparserWasmSha256"],
                })
                lock.write_text(json.dumps(dict(pins, daslangHostSha256="0" * 64)), encoding="utf-8")
                with self.assertRaisesRegex(RuntimeError, "SHA-256 mismatch for daslangHostSha256"):
                    build.archive_hashes()
                lock.write_text(json.dumps(pins), encoding="utf-8")
                build.archives[0].write_bytes(b"corrupt")
                with self.assertRaisesRegex(RuntimeError, "SHA-256 mismatch vs NOVA_VENDOR_LOCK"):
                    build.archive_hashes()
                del os.environ["NOVA_VENDOR_LOCK"]
                with self.assertRaisesRegex(RuntimeError, "vendor SHA-256 mismatch"):
                    build.archive_hashes()

    def test_second_run_must_have_one_bounded_sample(self):
        with tempfile.TemporaryDirectory() as tmp:
            build = verifier["Build"](Path(tmp))
            for repeat, error in (
                ("", "expected 1 METRIC"),
                (METRIC + "\n" + METRIC, "expected 1 METRIC"),
                (METRIC.replace("w50_bytes=8068", "w50_bytes=9000"), "W50 > W1"),
                (METRIC.replace("wmax_bytes=8068", "wmax_bytes=9000"), "invalid peak"),
            ):
                with self.subTest(repeat=repeat), self.assertRaisesRegex(RuntimeError, error):
                    build.audit(METRIC, repeat)

    def test_timing_is_not_part_of_deterministic_trace(self):
        split = verifier["split_run"]
        first, sample1 = split("  trace  \n\n" + METRIC + "\n")
        second, sample2 = split("trace\n" + METRIC.replace("1844.910", "2000.050"))
        self.assertEqual(first, ["trace"])
        self.assertEqual(first, second)
        self.assertNotEqual(sample1["elapsed_ms"], sample2["elapsed_ms"])

    def test_split_run_rejects_fail_marker_and_bad_metric_cardinality(self):
        split = verifier["split_run"]
        for payload, pattern in (
            ("PASS PRECHECK\nFAIL line=42 expr=bad\n" + METRIC, "runtime failure detected"),
            ("PASS PRECHECK\n", "expected 1 METRIC line, got 0"),
            (METRIC + "\n" + METRIC, "expected 1 METRIC line, got 2"),
        ):
            with self.subTest(pattern=pattern), self.assertRaisesRegex(RuntimeError, pattern):
                split(payload)

    def test_reject_contradictory_or_incomplete_metrics(self):
        for metric in (
            "",
            "SUMMARY target=wasm32",
            METRIC + " malformed_token",
            METRIC + " =123",
            METRIC + " extra=",
            METRIC.replace("wasm32", "native"),
            METRIC + " w1_bytes=9000",
            METRIC.replace("w50_bytes=8068", "w50_bytes=-1"),
            METRIC.replace("w1_bytes=8068", "w1_bytes=8068B"),
            METRIC.replace("steady_bytes=3796", "steady_bytes=0"),
            METRIC.replace("steady_bytes=3796", "steady_bytes=8069"),
            METRIC.replace("w50_bytes=8068", "w50_bytes=8069"),
            METRIC.replace("wmax_bytes=8068", "wmax_bytes=8067"),
            METRIC.replace("wmax_bytes=8068", "wmax_bytes=8069"),
            METRIC.replace("global_peak_bytes=8625", "global_peak_bytes=1"),
            METRIC.replace("wasm_linear_w1=33554432", "wasm_linear_w1=0"),
            METRIC.replace("wasm_linear_w50=33554432", "wasm_linear_w50=16777216"),
            METRIC.replace("wasm_linear_max=33554432", "wasm_linear_max=67108864"),
            METRIC.replace("wasm_linear_max=33554432", "wasm_linear_max=0"),
            METRIC.replace("1844.910", "nan"),
            METRIC.replace("1844.910", "inf"),
            METRIC.replace("1844.910", "1844.91"),
            METRIC.replace("1844.910", "1844.9100"),
            METRIC.replace("1844.910", "-1.000"),
            METRIC.replace("steady_bytes=3796 ", ""),
        ):
            with self.subTest(metric=metric), self.assertRaises(RuntimeError):
                verifier["parse_metric_line"](metric)

    def test_parse_metric_line_accepts_tight_valid_boundary(self):
        tight = (
            "METRIC target=wasm32 w1_bytes=4096 w50_bytes=4096 wmax_bytes=4096 steady_bytes=4096 "
            "global_peak_bytes=4096 wasm_linear_w1=33554432 wasm_linear_w50=33554432 "
            "wasm_linear_max=33554432 elapsed_ms=0.001"
        )
        parsed = verifier["parse_metric_line"](tight)
        self.assertEqual(parsed["w1_bytes"], "4096")
        self.assertEqual(parsed["elapsed_ms"], "0.001")

    def test_audit_accepts_valid_deterministic_runs_and_hashes_trace(self):
        with tempfile.TemporaryDirectory() as tmp:
            build, fake_hashes, fake_run = _prepare_mock_build(tmp)
            with patch.object(build, "run", side_effect=fake_run), patch.object(
                build, "archive_hashes", return_value=dict(fake_hashes)
            ):
                report = build.audit(VALID_OUTPUT, VALID_OUTPUT_REPEAT)
            self.assertEqual(report["checks"], 4500)
            self.assertEqual(report["contexts_created"], 501)
            self.assertEqual(report["contexts_destroyed"], 501)
            self.assertEqual(report["digest"], "d5aa30a7574aef4d6d058a6ebad203e8ea3f126ac28787b09cb2501493d2515a")
            self.assertEqual(report["deterministic_lines"], VALID_TRACE_LINES)
            self.assertEqual(
                report["deterministic_sha256"],
                hashlib.sha256("\n".join(VALID_TRACE_LINES).encode("utf-8")).hexdigest(),
            )
            self.assertNotEqual(report["metrics"]["elapsed_ms"], report["repeat_metrics"]["elapsed_ms"])

    def test_audit_rejects_determinism_divergence_across_repeats(self):
        with tempfile.TemporaryDirectory() as tmp:
            build, fake_hashes, fake_run = _prepare_mock_build(tmp)
            diverged_cases = (
                VALID_OUTPUT_REPEAT.replace("scores=4210", "scores=4211"),
                VALID_OUTPUT_REPEAT.replace("d5aa30a7574a", "000000000000"),
                VALID_OUTPUT_REPEAT + "\nPASS EXTRA_LINE",
            )
            for repeat in diverged_cases:
                with self.subTest(repeat=repeat[:40]), patch.object(
                    build, "run", side_effect=fake_run
                ), patch.object(build, "archive_hashes", return_value=dict(fake_hashes)):
                    with self.assertRaisesRegex(RuntimeError, "deterministic output diverged"):
                        build.audit(VALID_OUTPUT, repeat)

    def test_audit_rejects_missing_markers_bad_checkpoints_digest_summary_and_contexts(self):
        cases = [
            (
                "missing precheck",
                [l for l in VALID_TRACE_LINES if not l.startswith("PASS PRECHECK")],
                "missing required marker: PASS PRECHECK",
            ),
            (
                "missing core26",
                [l for l in VALID_TRACE_LINES if not l.startswith("PASS CORE26_CONTRACT")],
                "missing required marker: PASS CORE26_CONTRACT",
            ),
            (
                "missing torture50",
                [l for l in VALID_TRACE_LINES if not l.startswith("PASS TORTURE_50")],
                "missing required marker: PASS TORTURE_50",
            ),
            (
                "too few checkpoints",
                [l for l in VALID_TRACE_LINES if "c=25 " not in l],
                "expected 4 cycle checkpoints, got 3",
            ),
            (
                "too many checkpoints",
                [*VALID_TRACE_LINES[:4], VALID_TRACE_LINES[3], *VALID_TRACE_LINES[4:]],
                "expected 4 cycle checkpoints, got 5",
            ),
            (
                "bad checkpoint ctx_peak",
                [l.replace("ctx_peak=4", "ctx_peak=5", 1) if "c=10 " in l else l for l in VALID_TRACE_LINES],
                "bad checkpoint",
            ),
            (
                "bad checkpoint steady_eq",
                [l.replace("steady_eq=1", "steady_eq=0", 1) if "c=25 " in l else l for l in VALID_TRACE_LINES],
                "bad checkpoint",
            ),
            (
                "truncated digest",
                [l.replace("d5aa30a7574aef4d6d058a6ebad203e8ea3f126ac28787b09cb2501493d2515a", "deadbeef") for l in VALID_TRACE_LINES],
                "missing deterministic SHA-256 digest",
            ),
            (
                "uppercase digest",
                [l.replace("d5aa30a7574aef4d6d058a6ebad203e8ea3f126ac28787b09cb2501493d2515a", "D5AA30A7574AEF4D6D058A6EBAD203E8EA3F126AC28787B09CB2501493D2515A") for l in VALID_TRACE_LINES],
                "missing deterministic SHA-256 digest",
            ),
            (
                "zero summary checks",
                [l.replace("checks=4500", "checks=0") for l in VALID_TRACE_LINES],
                "missing SUMMARY checks line",
            ),
            (
                "leaked bytes in summary",
                [l.replace("bytes=0", "bytes=16") if l.startswith("SUMMARY ") else l for l in VALID_TRACE_LINES],
                "missing required marker: active=0 bytes=0 leaked_ctx=0 clean=1",
            ),
            (
                "created != destroyed ctx",
                [l.replace("destroyed_ctx=501", "destroyed_ctx=500") for l in VALID_TRACE_LINES],
                "context mismatch",
            ),
            (
                "zero created ctx",
                [l.replace("created_ctx=501 destroyed_ctx=501", "created_ctx=0 destroyed_ctx=0") for l in VALID_TRACE_LINES],
                "context mismatch",
            ),
        ]
        for label, lines, expected_error in cases:
            payload = "\n".join([*lines, METRIC])
            with self.subTest(case=label), tempfile.TemporaryDirectory() as tmp:
                build, fake_hashes, fake_run = _prepare_mock_build(tmp)
                with patch.object(build, "run", side_effect=fake_run), patch.object(
                    build, "archive_hashes", return_value=dict(fake_hashes)
                ):
                    with self.assertRaisesRegex(RuntimeError, expected_error):
                        build.audit(payload, payload)

    def test_audit_rejects_symbol_leak_map_gap_empty_imports_and_archive_drift(self):
        for label, kwargs, drift_hashes, expected_error in (
            ("vendor das symbol", {"symbols": "0000 T das::Context::restart()\n"}, False, "vendor or STL symbols"),
            ("stl vector symbol", {"symbols": "0000 T std::vector<int>::push_back\n"}, False, "vendor or STL symbols"),
            ("stl libc++ string symbol", {"symbols": "0000 T std::__1::basic_string<char>::size\n"}, False, "vendor or STL symbols"),
            ("missing compileDaScript in map", {"map_text": VALID_MAP_CONTENT.replace("compileDaScript", "noop")}, False, "interpreter or session absent from map"),
            ("missing bridge.o in map", {"map_text": VALID_MAP_CONTENT.replace("bridge.o", "stub.o")}, False, "interpreter or session absent from map"),
            ("empty wasm imports", {"imports": "[]"}, False, "wasm imports empty"),
            ("archive drift mid-run", {}, True, "vendor archives changed during verification"),
        ):
            with self.subTest(case=label), tempfile.TemporaryDirectory() as tmp:
                build, fake_hashes, fake_run = _prepare_mock_build(tmp, **kwargs)
                returned_hashes = dict(fake_hashes)
                if drift_hashes:
                    returned_hashes["libnova_das_full.a"] = "f" * 64
                with patch.object(build, "run", side_effect=fake_run), patch.object(
                    build, "archive_hashes", return_value=returned_hashes
                ):
                    with self.assertRaisesRegex(RuntimeError, expected_error):
                        build.audit(VALID_OUTPUT, VALID_OUTPUT_REPEAT)

    def test_fingerprint_is_deterministic_and_no_pycache_created(self):
        fp1 = verifier["fingerprint"]()
        fp2 = verifier["fingerprint"]()
        self.assertEqual(fp1, fp2)
        self.assertIn("tests/stress_hot_reload/test_stress_hot_reload.cpp", fp1)
        self.assertIn("tests/stress_hot_reload/verify.py", fp1)
        self.assertIn("tests/stress_hot_reload/test_verify.py", fp1)
        self.assertTrue(sys.dont_write_bytecode)
        pycache_entries = list(HERE.rglob("__pycache__")) + list(HERE.rglob("*.pyc"))
        self.assertEqual(pycache_entries, [])


if __name__ == "__main__":
    unittest.main()
