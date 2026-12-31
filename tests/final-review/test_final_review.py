"""Negative controls for the TASK-006-03 aggregator, without running compilers."""
import contextlib
import copy
import io
import json
import sys
import unittest
from unittest import mock
from pathlib import Path
import runpy
import tempfile
import xml.etree.ElementTree as ET

import verify


class AuditTests(unittest.TestCase):
    def setUp(self):
        self.plan = [["syntax", 0, False], ["syntax", 1, False], ["old_logic", 0, False],
                     ["static_label", 0, False], ["clipped", 0, False], ["clipped", 1, True], ["budget", 0, False]]
        outcomes = ("compile", "pass", "failed", "failed", "failed", "pass", "timeout")
        self.rows = [dict(trial=t, repair=r, manual=m, status=s)
                     for (t, r, m), s in zip(self.plan, outcomes, strict=True)]
        self.results = [dict(name=n, revision="abc", commands=[dict(exit_code=0)], status="pass", batch_id="run1", metrics={"fixture": True})
                        for n in ("rhi", "blind")]

    def test_full_denominator(self):
        self.assertEqual(verify.blind_counts(self.plan, self.rows),
                         dict(rounds=7, autonomous=1, assisted=1, unfinished=5))

    def test_drop_or_replace_unfinished(self):
        with self.assertRaises(ValueError):
            verify.blind_counts(self.plan[:-1], self.rows[:-1])
        with self.assertRaises(ValueError):
            verify.blind_counts(self.plan, [self.rows[1], *self.rows[1:]])
        self.rows[2]["status"] = "pass"
        with self.assertRaises(ValueError):
            verify.blind_counts(self.plan, self.rows)


    def test_window_stack_exact_three_profiles(self):
        wstack = runpy.run_path(str(verify.ROOT / "tests/ui_window_stack/verify.py"))
        self.assertEqual(len(verify.WINDOW_CASES), 25)
        self.assertEqual(verify.WINDOW_CASES, tuple(f"PASS {case} " for case in wstack["EXPECTED_SUITES"]))
        summary = "suites=25/25 checks=6863 failures=0 allocs=13820/13820 leaks=0 overall_fp=697f2f21b3c74377"
        log = f"ALL CHECKS PASSED: targets=3(wasm,wasm_asan,wasm_ubsan) {summary} parity=100%"
        base_lines = [f"PASS WSTACK-{i:02} ok" for i in range(1, 26)] + ["UI_WINDOW_STACK_TESTS " + summary]
        perf_by_target = {
            "wasm": "PERF_METRIC shallow_route_us=28.37 stack_bytes=65536",
            "wasm_asan": "PERF_METRIC shallow_route_us=1574.73 stack_bytes=65536",
            "wasm_ubsan": "PERF_METRIC shallow_route_us=66.31 stack_bytes=65536",
        }
        data = dict(crossTargetParity=True, targets={
            name: dict(sanitizer=mode, suites="25/25", checks=6863, failures=0, leaks=0, allocs=13820,
                       deallocs=13820, mapBytes=1, binaryBytes=1, rmluiSymbolLines=1,
                       stackBytes=65536, perfMetrics=dict(stack_bytes=65536),
                       overallFingerprint="697f2f21b3c74377",
                       outputLines=[*base_lines[:12], perf_by_target[name], *base_lines[12:]])
            for name, mode in (("wasm", "none"), ("wasm_asan", "address"), ("wasm_ubsan", "undefined"))
        })
        self.assertEqual(verify.window_metrics(data, log), data)
        # Cross-profile agreement cannot rescue an incomplete or duplicated sequence.
        for mistake in ("legacy_13", "legacy_17", "duplicate", "reordered", "missing"):
            bad = copy.deepcopy(data)
            for row in bad["targets"].values():
                lines = row["outputLines"]
                if mistake == "legacy_13":
                    row["suites"] = "13/13"
                    del lines[-13:-1]
                    lines[-1] = lines[-1].replace("25/25", "13/13")
                elif mistake == "legacy_17":
                    row["suites"] = "17/17"
                    del lines[-9:-1]
                    lines[-1] = lines[-1].replace("25/25", "17/17")
                elif mistake == "duplicate":
                    lines[-2] = lines[-3]
                elif mistake == "reordered":
                    lines[-3], lines[-2] = lines[-2], lines[-3]
                else:
                    del lines[-2]
            expected_log = (log.replace("25/25", "13/13") if mistake == "legacy_13"
                            else log.replace("25/25", "17/17") if mistake == "legacy_17" else log)
            with self.subTest(mistake=mistake), self.assertRaises(ValueError):
                verify.window_metrics(bad, expected_log)
        for name in data["targets"]:
            for change in [None, dict(outputLines=[]), dict(outputLines=base_lines.copy()),
                           dict(outputLines=[*base_lines[:12], "PERF_METRIC stack_bytes=131072", *base_lines[12:]]),
                           dict(outputLines=[*base_lines[:9], perf_by_target[name], base_lines[-1]]),
                           dict(suites="9/9"), dict(stackBytes=131072), dict(perfMetrics=dict(stack_bytes=131072)),
                           dict(sanitizer="wrong"), dict(checks=0),
                           dict(overallFingerprint="0" * 16), dict(leaks=1), dict(binaryBytes=0)]:
                with self.subTest(name=name, change=change), self.assertRaises(ValueError):
                    bad = copy.deepcopy(data)
                    if change is None:
                        bad["targets"].pop(name)
                    else:
                        bad["targets"][name].update(change)
                    verify.window_metrics(bad, log)
        bad_parity = copy.deepcopy(data)
        bad_parity["targets"]["wasm_ubsan"]["outputLines"][0] = "PASS WSTACK-01 mutated"
        with self.assertRaises(ValueError):
            verify.window_metrics(bad_parity, log)
        for old in ("native", "windows-x64-mingw"):
            bad = copy.deepcopy(data)
            bad["targets"][old] = {}
            with self.assertRaises(ValueError):
                verify.window_metrics(bad, log)
        with self.assertRaises(ValueError):
            verify.window_metrics(data, log.replace("targets=3", "targets=4"))
        with self.assertRaises(ValueError):
            verify.window_metrics(data, log.replace("parity=100%", "parity=99%"))
        with self.assertRaises(ValueError):
            verify.window_metrics(dict(data, crossTargetParity=False), log)

    def test_mixed_batches_skips_and_tampered_logs(self):
        names = ["rhi", "blind"]
        for field, value in (("batch_id", "run2"), ("artifact_sha256", "f" * 64)):
            rows = copy.deepcopy(self.results)
            rows[-1][field] = value
            with self.assertRaisesRegex(ValueError, "mixed"):
                verify.batch_gate(names, rows, "abc", "run1")
        for key in ("timed_out", "skipped"):
            rows = copy.deepcopy(self.results)
            rows[0]["commands"][0][key] = True
            self.assertFalse(verify.batch_gate(names, rows, "abc", "run1"))
        with self.assertRaises(ValueError):
            verify.batch_gate([], [], "abc", "run1")
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp) / "scripts"
            folder.mkdir()
            log = folder / "run.log"
            log.write_text("Ran 1 test in 0.03s\n\nOK\n")
            row = dict(self.results[0], name="scripts", metrics=verify.unittest_metrics(log.read_text()),
                       commands=[dict(step="run", log=str(log), sha256=verify.digest(log), exit_code=0)])
            verify.save(folder.parent / "plan.json", dict(revision="abc", batch_id="run1", expected=["scripts"]))
            verify.save(folder / "audit.json", row)
            self.assertTrue(verify.batch_gate(["scripts"], [row], "abc", "run1", folder.parent))
            log.write_text("Ran 0 tests in 0.03s\n\nOK\n")
            self.assertFalse(verify.batch_gate(["scripts"], [row], "abc", "run1", folder.parent))

    def test_ci_and_suite_inventory_denominators(self):
        frozen = {p: "a" * 64 for p in verify.SUITES.values()}
        frozen["docs/roadmap.md"] = "b" * 64
        for tier, count, planned in (("pr", 4, 9), ("nightly", 35, 40), ("release", 41, 46)):
            active = verify.resolve_active_suites(verify.ROOT, tier=tier)
            audit = verify.ledger(verify.ROOT, [], frozen, active, tier, inventory_only=True)
            self.assertTrue(verify.inventory_complete(audit), audit["ci"]["errors"])
            self.assertEqual(len(audit["ci"]["selected"]), planned)
            self.assertEqual(audit["ci"]["selected"], [*verify.GATES, *active, *verify.PROFILES])
            self.assertEqual(audit["ci"]["runtime2d_suites"], 28)
            self.assertEqual(len(audit["ci"]["window_profiles"]), 3)
            self.assertEqual(sum(map(len, audit["ci"]["performance"].values())), 14)
            self.assertEqual(len(audit["ci"]["ctest"]), 30)
            self.assertEqual(audit["suite_inventory"]["counts"]["not_run"], count)
            active.pop("web_host")
            audit["suite_inventory"] = verify.suite_inventory(frozen, active, [], tier)
            self.assertEqual(audit["suite_inventory"]["missing_required"], ["web_host"])
            self.assertFalse(verify.inventory_complete(audit))
        for native in ("tests/asan_native/verify.py", "shells/windows_dx12/tests/verify_windows.py"):
            self.assertTrue((verify.ROOT / native).is_file())
            self.assertEqual(verify.classify_outside_batch(native)[0], "device_or_external_blocked")
            self.assertNotIn(native, verify.SUITES.values())
        for path in ("tests/animation/verify.py", "tests/asan_native/verify_unknown.py", "examples/demo/verify.py",
                     "tests/save/verify.py", "tests/minigame_wx/verify.py"):
            inv = verify.suite_inventory({**frozen, path: "c" * 64}, verify.SUITES, [])
            self.assertEqual(inv["uncategorized_scripts"], [path])
        audit["ci"]["ok"] = False
        audit["suite_inventory"] = verify.suite_inventory(frozen, verify.SUITES, [])
        self.assertFalse(verify.inventory_complete(audit))


    def test_inventory_requires_the_wasm_link_map_reader_and_its_regression(self):
        is_file = Path.is_file
        for entry in ("scripts/wasm_link_map.py", "scripts/test_shader_runtime_map.py"):
            missing = verify.ROOT / entry
            with self.subTest(entry=entry), mock.patch.object(
                    Path, "is_file", lambda path: path != missing and is_file(path)):
                audit = verify.ci_inventory(verify.ROOT, "release")
                self.assertFalse(audit["ok"])
                self.assertIn("missing " + entry, audit["errors"])

    def test_local_inventory_rejects_missing_or_reduced_contracts(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertFalse(verify.ci_inventory(Path(tmp), "release")["ok"])
        with mock.patch.dict(verify.WINDOW_PROFILES, {"wasm": "none"}, clear=True):
            self.assertFalse(verify.ci_inventory(verify.ROOT, "release")["ok"])
        load = runpy.run_path

        def reduced(path):
            data = load(path)
            if "RUNTIME2D_SUITES" in data:
                data["RUNTIME2D_SUITES"] -= 1
            return data

        with mock.patch.object(runpy, "run_path", side_effect=reduced):
            self.assertFalse(verify.ci_inventory(verify.ROOT, "release")["ok"])
        with mock.patch.object(verify, "WINDOW_CASES", verify.WINDOW_CASES[:17]):
            self.assertFalse(verify.ci_inventory(verify.ROOT, "release")["ok"])

    def test_historical_controls_do_not_replace_or_block_current_evidence(self):
        frozen = {p: "a" * 64 for p in verify.SUITES.values()}
        frozen["docs/roadmap.md"] = "b" * 64
        for folders in verify.EVIDENCE.values():
            frozen.update({f"{p}/evidence.md": "c" * 64 for p in folders.split()})
        active = verify.resolve_active_suites(verify.ROOT, tier="pr")
        results = [dict(name=n, status="pass") for n in active]
        with tempfile.TemporaryDirectory() as tmp, mock.patch.object(verify, "TEMP", Path(tmp)), \
                mock.patch.object(verify, "combined_shells", return_value=dict(
                    input=tmp, status="unverified", error="missing seal", cells=[])):
            audit = verify.ledger(verify.ROOT, results, frozen, active, "pr")
        controls = [*audit["historical_modules"], audit["combined_shells"]]
        self.assertEqual(len(controls), 5)
        for row in controls:
            self.assertEqual(row["scope"], "historical_only")
            self.assertEqual(row["status"], "unverified")
            self.assertTrue(row["error"])
        self.assertTrue(verify.engineering_checks(audit, active, []))
        self.assertFalse(verify.engineering_checks(audit, active, ["drift"]))
        audit["suite_inventory"]["counts"]["pass"] += 1
        self.assertFalse(verify.engineering_checks(audit, {**active, "c41_swap": ""}, []))
        audit["suite_inventory"]["counts"]["pass"] -= 1
        audit["evidence"]["M0"][0]["status"] = "unverified"
        self.assertFalse(verify.engineering_checks(audit, active, []))

    def test_current_core_report_shapes_and_retired_profiles(self):
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / "run").mkdir()
            (folder / "artifacts").mkdir()
            (folder / "wasm").mkdir()
            (folder / "wasm/recovery.log").write_text("RECOVER reload tick=9 bindings=2 signals=1 unchanged=1\n")
            (folder / "run.log").write_text("shipping 0 DebugDraw symbols\nPASS tests/e2e_script_ui\n")
            verify.save(folder / "artifacts/diff_report.json", {"comparisons": [{"passed": True}]})
            diag_profiles = ["DEBUG", "DEVELOPMENT", "SHIPPING"]
            wasm = dict(checks=2, leaks=0, overallHash="abcd")
            profiles = {"wasm", "wasm_address", "wasm_undefined"}
            seed = dict(ops=52000, stale_rej=1)
            probes = {m: dict(status="LIVE", defect_exit_code=1, clean_exit_code=0)
                      for m in ("undefined", "address")}
            samples = {
                "rhi": (dict(result="PASS", failures=[], check_docs_exit=0, scripts_unittest_exit=0,
                             conf04=dict(stress=dict(null={}, webgl2={}))),
                        lambda d: d["conf04"]["stress"].update(vulkan={})),
                "diagnostics": (dict(profiles=diag_profiles, deterministic_results={p: {"wasm": ["ok"]}
                                     for p in diag_profiles}, bench_summary=dict(wasm_development="a", wasm_shipping="b")),
                                lambda d: d["bench_summary"].update(native_development="a", native_shipping="b")),
                "reload": (dict(result="PASS", failures=[], checks_total=1, checks_passed=1,
                                test_summary={"wasm": {"checks": 1}}),
                           lambda d: d["test_summary"].update(native={})),
                "fuzz04": (dict(archives={"wasm": "abc"}, median_us={"wasm": [1]}),
                           lambda d: d["archives"].update(native={})),
                "runtime": (dict(fuzz01=dict(emscripten_wasm32=probes),
                                 fuzz02=dict(seeds=dict(primary={p: seed for p in profiles}, secondary={"wasm": seed}),
                                             reducer=dict(replays={p: {} for p in profiles})),
                                 fuzz03={p: {} for p in profiles}),
                            lambda d: d["fuzz02"]["seeds"]["primary"].update(native=seed)),
                "reload_dascript": (dict(deterministic=True, targets={"wasm": {}}, version="0.6.6",
                                         revision="886801f9d006a878deb83de86f73f02545459338"),
                                    lambda d: d["targets"].update(native={})),
                "e2e_script_ui": (dict(deterministic=True, targets={"wasm": wasm}, **wasm),
                                  lambda d: d["targets"].update(native={})),
                "export": (dict(status="PASS", exportedTargets=["web", "macos", "ios", "windows", "android", "headless"],
                                signedTemplates=["web/WebGL2", "macos/Metal", "ios/Metal", "windows/D3D12",
                                                 "android/Vulkan", "android/GLES3", "headless/None"],
                                releaseChecklistSummary=dict(approvedCount=0, blockedCount=1, targetCount=8,
                                                             uncertifiedCount=7)),
                           lambda d: d["exportedTargets"].__setitem__(0, "windows")),
            }
            for name, (data, mutate) in samples.items():
                with self.subTest(name=name):
                    run = folder / "run" if name in verify.SUBDIR_SUITES else folder
                    path = run / ("verification_summary.json" if name in ("rhi", "reload") else "summary.json")
                    verify.save(path, data)
                    tracked = []
                    verify.suite_metrics(name, folder, lambda p: tracked.append(p) or p)
                    if name == "rhi":
                        self.assertIn(folder / "artifacts/diff_report.json", tracked)
                    if name == "fuzz04":
                        self.assertIn(folder / "wasm/recovery.log", tracked)
                    mutate(data)
                    verify.save(path, data)
                    with self.assertRaises(ValueError):
                        verify.suite_metrics(name, folder)

    def test_spliced_revision(self):
        self.assertTrue(verify.batch_gate(["rhi", "blind"], self.results, "abc", "run1"))
        self.results[1]["revision"] = "def"
        with self.assertRaises(ValueError):
            verify.batch_gate(["rhi", "blind"], self.results, "abc", "run1")

    def test_exit_code_cannot_be_hidden_or_omitted(self):
        self.results[0]["commands"][0]["exit_code"] = 9
        self.assertFalse(verify.batch_gate(["rhi", "blind"], self.results, "abc", "run1"))
        with self.assertRaises(ValueError):
            verify.batch_gate(["rhi", "blind"], self.results[1:], "abc", "run1")
        with self.assertRaises(ValueError):
            verify.batch_gate(["rhi", "blind"], self.results[1:] * 2, "abc", "run1")

    def test_absent_device_never_passes(self):
        gaps = verify.hardware_gaps()
        self.assertEqual({g["host"] for g in gaps}, {"Desktop browser", "Physical mobile browser"})
        for row in gaps:
            self.assertEqual(row["status"], "NOT_PASSED_MISSING_DEVICE_EVIDENCE")
            self.assertIsNone(row["measured"])
            self.assertIsNone(row["delta"])

    def test_required_2d_suites_are_scheduled_exactly_once(self):
        self.assertEqual(len(verify.CORE_SUITES), 8)
        self.assertEqual(len(verify.PLATFORM_SUITES), 8)
        self.assertEqual(len(verify.SPECIAL_SUITES), 6)
        self.assertNotIn("asan_native", verify.SUITES)
        self.assertEqual(len(verify.INDUSTRIAL_SUITES), 19)
        self.assertEqual(len(verify.SUITES), 41)
        self.assertNotIn("windows_host", verify.SUITES)
        self.assertNotIn("minigame_wx", verify.SUITES)
        self.assertNotIn("ANIMATION", verify.TEST_OPTIONS)
        self.assertTrue(set(verify.CORE_SUITES) <= set(verify.SUITES))
        self.assertTrue(set(verify.PLATFORM_SUITES) <= set(verify.SUITES))
        self.assertTrue(set(verify.INDUSTRIAL_SUITES) <= set(verify.SUITES))
        self.assertEqual(
            set(verify.SPECIAL_SUITES),
            {"render2d_gpu", "dascript_aot", "c41_swap",
             "e2e_script_ui", "entity_handle_compat", "abi_compat"},
        )
        self.assertEqual(
            set(verify.INDUSTRIAL_SUITES),
            {
                "check01_batcher_gpu", "check02_asset_evict", "check03_bundle_peak",
                "check04_job_gameplay", "probe08_gpu", "wasm_budget_2d",
                "shader_runtime", "soak_2d_lifecycle",
                "ui_window_stack", "runtime_2d",
                "sust01_container_san", "sust03_compat_migration", "sust04_crash_diag",
                "wire03_rendergraph_2d", "wire05_shader_prewarm",
                "wire07_generated_bindings", "data01_cook_runtime",
                "data03_ui_autobind", "bud02_memory_attribution",
            },
        )
        for serial_special in (
            "render2d_gpu", "dascript_aot", "c41_swap",
            "check01_batcher_gpu", "check02_asset_evict", "check04_job_gameplay",
            "probe08_gpu", "wasm_budget_2d", "soak_2d_lifecycle",
            "runtime_2d",
            "sust01_container_san", "sust04_crash_diag",
            "wire03_rendergraph_2d", "wire05_shader_prewarm",
            "data03_ui_autobind", "bud02_memory_attribution",
        ):
            self.assertIn(serial_special, verify.SERIAL_SUITES)
        for ind in verify.INDUSTRIAL_SUITES:
            self.assertIn(ind, verify.WASM_SUITES)
            self.assertIn(ind, verify.SUBDIR_SUITES)
        for name, rel in verify.SUITES.items():
            self.assertTrue((verify.ROOT / rel).is_file(), f"missing suite script for {name}: {rel}")
        for name, path in verify.SEPARATE_EVIDENCE_SUITES.items():
            self.assertTrue((verify.ROOT / path).is_file(), f"missing separate entry for {name}")
            self.assertTrue((verify.ROOT / path).with_name("evidence.md").is_file(), f"missing evidence for {name}")
        scheduled = [n for g in verify.PARALLEL_GROUPS for n in g] + list(verify.SERIAL_SUITES)
        expected = list(verify.SUITES) + list(verify.PROFILES)
        self.assertEqual(len(scheduled), len(expected))
        self.assertEqual(set(scheduled), set(expected))
        for gpu_or_perf in ("rhi", "bundle", "export", "web_host", "device", "final_device",
                            "diagnostics", "check01_batcher_gpu", "probe08_gpu", "wasm_budget_2d", "runtime_2d"):
            self.assertIn(gpu_or_perf, verify.SERIAL_SUITES)

    def test_combined_shell_swap_cannot_be_conflated(self):
        delta_c11, status_c11 = verify.classify_combined_cell("C11", 1812756, True)
        self.assertEqual(delta_c11, 612756)
        self.assertEqual(status_c11, "over_reference")
        delta_c41, status_c41 = verify.classify_combined_cell("C41", 800885, False)
        self.assertEqual(delta_c41, -399115)
        self.assertEqual(status_c41, "under_reference_swap_unverified")
        delta_c21, status_c21 = verify.classify_combined_cell("C21", 294256, False)
        self.assertEqual(delta_c21, -905744)
        self.assertEqual(status_c21, "static_only")
        with self.assertRaises(ValueError):
            verify.classify_combined_cell("C21", 294256, True)

    def test_inventory_preserves_unselected_failed_and_missing(self):
        frozen = {"tests/a/verify.py": "a", "tests/b/verify.py": "b", "tests/a/evidence.md": "doc",
                  "tests/final-review/verify.py": "aggregator", "tests/c/verify_more.py": "c"}
        active = {"a": "tests/a/verify.py", "b": "tests/b/verify.py", "d": "tests/d/verify.py"}
        inv = verify.suite_inventory(frozen, active, [dict(name="a", status="fail")])
        self.assertEqual(inv["counts"], dict(fail=1, outside_batch=1, missing_script=1, not_run=1, **{"pass": 0}))
        self.assertFalse(inv["complete"])
        with self.assertRaises(ValueError):
            verify.suite_inventory(frozen, dict(active, duplicate="tests/a/verify.py"), [])

    def test_c41_swap_requires_own_trace(self):
        v = dict(instances=1, pageLoadCount=1, frameCount=13, touchCount=3,
                 requestCounts={"C41.wasm": 1, "A.nvprog": 2, "B.nvprog": 1},
                 compilerEntryCount=0, sourceReadCount=0, glErrors=0, uiLiveGeometries=0, foundationLeaks=0,
                 loadResults=[dict(rc=i) for i in [0, -66, -60, -65, -67]] +
                             [dict(rc=0, label="swap_to_B"), dict(rc=0, label="swap_back_to_A")])
        data = dict(validation=v, status="PASS", sealSha256=verify.C41_SWAP_SEAL,
                    sealedByteIdenticalPrePost=True, c41BrotliBytes=803454, c41RawBytes=5497958,
                    frames=[{}] * 13, touches=[{}] * 3)
        verify.validate_c41(data)
        for old_seal in verify.C41_HISTORICAL_SEALS:
            previous = dict(data, sealSha256=old_seal, c41BrotliBytes=800885, c41RawBytes=5497916)
            verify.validate_c41(previous, historical=True)
            with self.assertRaises(ValueError):
                verify.validate_c41(previous)
            with self.assertRaises(ValueError):
                verify.validate_c41(dict(data, sealSha256=old_seal), historical=True)
            with self.assertRaises(ValueError):
                verify.validate_c41(dict(previous, sealSha256=verify.C41_SWAP_SEAL))
        with self.assertRaises(ValueError):
            verify.validate_c41(data, historical=True)
        with self.assertRaises(ValueError):
            verify.validate_c41(dict(data, c41BrotliBytes=1812756))
        v["loadResults"].pop(3)
        with self.assertRaises(ValueError):
            verify.validate_c41(data)

    def test_ui_checks_wasm_payload_without_gdi(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "run").mkdir()
            (root / "run.log").write_text("NOVA_UI_TESTS passed_units=18/18 failures=0", encoding="utf-8")
            path = root / "run/verify_report.json"
            wasm = dict(passedUnits=18, failures=0, binaryBytes=200, mapBytes=100)
            verify.save(path, dict(targets=dict(wasm=wasm)))
            verify.suite_metrics("ui", root)
            for field in ("passedUnits", "failures", "binaryBytes", "mapBytes"):
                bad = dict(wasm)
                bad.pop(field)
                verify.save(path, dict(targets=dict(wasm=bad), win32Gdi=True, crossTargetParity=True))
                with self.assertRaises(ValueError):
                    verify.suite_metrics("ui", root)

    def test_only_wasm_can_supply_root_2d_outputs(self):
        from pathlib import Path
        import tempfile
        self.assertEqual(verify.PROFILES, ("wasm-2d",))
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder / "CMakeCache.txt").write_text("NOVA_BUILD_HEADLESS:BOOL=ON\nNOVA_BUILD_RENDERING:BOOL=ON\n")
            for name in verify.REQUIRED_LIBS:
                (folder / name).write_bytes(b"archive")
            (folder / "test.exe").write_bytes(b"test")
            with self.assertRaises(ValueError):
                verify.build_inventory(folder, "native-2d")
            with self.assertRaises(ValueError):
                verify.build_inventory(folder, "wasm-2d")
            with (folder / "CMakeCache.txt").open("a") as f:
                f.write("BUILD_TESTING:BOOL=ON\n")
                for opt in verify.TEST_OPTIONS:
                    f.write(f"NOVA_BUILD_{opt}_TESTS:BOOL=ON\n")
            (folder / "test.wasm").write_bytes(b"test")
            with self.assertRaises(ValueError):
                verify.build_inventory(folder, "wasm-2d")
            (folder / "test.exe").unlink()
            verify.build_inventory(folder, "wasm-2d")
            (folder / "libnova_renderer_2d.a").unlink()
            with self.assertRaises(ValueError):
                verify.build_inventory(folder, "wasm-2d")

    def test_build_needs_configure_and_link(self):
        row = dict(self.results[0], name=verify.PROFILES[0])
        self.assertFalse(verify.batch_gate([row["name"]], [row], "abc", "run1"))

    def test_zero_exit_without_test_execution_is_not_enough(self):
        for log in ("", "Ran 0 tests in 0.001s\n\nOK\n", "Ran 1 test in 0.001s\n\nOK (skipped=1)\n",
                    "Ran 2 tests in 0.001s\n\nFAILED (failures=1)\n"):
            with self.assertRaises(ValueError):
                verify.unittest_metrics(log)
        self.assertEqual(verify.unittest_metrics("Ran 2 tests in 0.001s\n\nOK\n")["tests_run"], 2)
        for name in ("scripts", "aggregator", "perf_gate", "web_host"):
            row = dict(self.results[0], name=name)
            self.assertFalse(verify.batch_gate([name], [row], "abc", "run1"))

    def test_wasm_requires_discovery_execution_and_junit(self):
        checker = runpy.run_path(str(verify.ROOT / "ci/check_ctest.py"))
        for name in verify.PROFILES:
            with self.subTest(name=name), tempfile.TemporaryDirectory() as tmp:
                folder = Path(tmp)
                plan = verify.profile_commands(name, verify.ROOT, folder, folder)
                self.assertEqual(tuple(s for s, _ in plan), verify.ROOT_STEPS)
                commands = dict(plan)
                for module in verify.TEST_OPTIONS:
                    self.assertIn(f"-DNOVA_BUILD_{module}_TESTS=ON", commands["configure"])
                self.assertIn("--no-tests=error", commands["ctest"])
                self.assertIn("--output-junit", commands["ctest"])
                self.assertIn("--junit", commands["validate"])
                for step in ("discover", "validate"):
                    self.assertEqual("--wasm" in commands[step], name == "wasm-2d")
                row = dict(self.results[0], name=name, commands=[dict(step=s, exit_code=0) for s in commands])
                self.assertFalse(verify.batch_gate([name], [row], "abc", "run1"))
                xml = ET.Element("testsuite")
                report = folder / "ctest.xml"
                ET.ElementTree(xml).write(report)
                with self.assertRaises(ValueError):
                    verify.ctest_metrics(verify.ROOT, folder, name)
                for test in checker["expected_tests"](wasm=name == "wasm-2d"):
                    ET.SubElement(xml, "testcase", name=test, status="run")
                ET.ElementTree(xml).write(report)
                row["metrics"] = dict(ctest=verify.ctest_metrics(verify.ROOT, folder, name))
                self.assertTrue(verify.batch_gate([name], [row], "abc", "run1"))
                row["commands"].pop(3)
                self.assertFalse(verify.batch_gate([name], [row], "abc", "run1"))
                ET.SubElement(xml[0], "skipped")
                ET.ElementTree(xml).write(report)
                with self.assertRaises(ValueError):
                    verify.ctest_metrics(verify.ROOT, folder, name)

    def test_compiled_web_host_needs_lifecycle_input_and_shutdown(self):
        trace = "PASS WEB_HOST runtime-2d backend=WebGL2 lifecycle=ok input=ok shutdown=ok ime=ok"
        self.assertIn("delivery", verify.web_delivery(trace))
        for bad in ("", "PASS WEB_HOST", trace.replace("input=ok", "input=failed"),
                    trace.replace(" shutdown=ok", ""), trace.removesuffix(" ime=ok"),
                    trace.replace("ime=ok", "ime=failed"), trace + " incomplete",
                    trace + "\n" + trace, trace + "\n" + trace.replace("ime=ok", "ime=failed")):
            with self.assertRaises(ValueError):
                verify.web_delivery(bad)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "run").mkdir()
            (root / "run.log").write_text(trace + "\n", encoding="utf-8")
            full_trace = dict(lifecycle="ok", input="ok", ime="ok", surface="ok", identity="ok", shutdown="ok")
            report = dict(passed=True, checks=[dict(
                profile="release-2d-web-static", buildId="nova-1234",
                compiled=True, browserExecuted=True, physicalDeviceExecuted=False,
                trace=full_trace,
            )])
            path = root / "run/verification.json"
            verify.save(path, report)
            self.assertEqual(verify.suite_metrics("web_host", root)["checks"][0]["trace"], full_trace)
            for field, value in (("compiled", False), ("browserExecuted", False),
                                 ("physicalDeviceExecuted", True), ("buildId", "")):
                bad_report = copy.deepcopy(report)
                bad_report["checks"][0][field] = value
                verify.save(path, bad_report)
                with self.assertRaises(ValueError):
                    verify.suite_metrics("web_host", root)
            for bad_trace in (
                dict(lifecycle="ok", input="ok", shutdown="ok"),
                dict(full_trace, surface="fail"),
                dict(full_trace, ime="failed"),
                {k: v for k, v in full_trace.items() if k != "ime"},
                dict(full_trace, identity="fail"),
                {k: v for k, v in full_trace.items() if k != "surface"},
                {k: v for k, v in full_trace.items() if k != "identity"},
                dict(full_trace, extra="ok"),
            ):
                bad_report = copy.deepcopy(report)
                bad_report["checks"][0]["trace"] = bad_trace
                verify.save(path, bad_report)
                with self.assertRaises(ValueError):
                    verify.suite_metrics("web_host", root)

    def test_extra_suite_name_cannot_replace_gate_or_duplicate(self):
        for spec in ("docs=tests/vfx2d/verify.py", "foo=tests/rhi/verify.py",
                     "../dup=tests/vfx2d/verify.py", "again=tests/final-review/verify.py"):
            with self.assertRaises(ValueError):
                verify.resolve_active_suites(verify.ROOT, extra=[spec])

    def test_registered_evidence_files_exist(self):
        for stage, dirs in verify.EVIDENCE.items():
            for rel in dirs.split():
                self.assertTrue((verify.ROOT / rel / "evidence.md").is_file(),
                                f"missing evidence.md for {stage}: {rel}")

    def test_combined_cold_start_tail_cannot_be_hidden(self):
        c11 = dict(n=20, completed=20, under1500=19, process=dict(median=1239.1, p95=1426.2, max=1672.4))
        c41 = dict(n=20, completed=20, under1500=16, process=dict(median=1358.8, p95=1709.7, max=1772.5))
        self.assertEqual(verify.audit_combined_cold_start(c11)["status"], "over_reference_tail")
        self.assertEqual(verify.audit_combined_cold_start(c41)["status"], "over_reference_tail")
        fast_but_max_over = dict(n=20, completed=20, under1500=20, process=dict(median=900.0, p95=1200.0, max=1500.5))
        self.assertEqual(verify.audit_combined_cold_start(fast_but_max_over)["status"], "over_reference_tail")
        with self.assertRaises(ValueError):
            verify.audit_combined_cold_start(dict(n=19, completed=19, under1500=19,
                                                  process=dict(median=900.0, p95=1000.0, max=1100.0)))

    def test_combined_shells_tampered_archive_fails_closed(self):
        from pathlib import Path
        import tempfile
        with tempfile.TemporaryDirectory() as tmp:
            bad = verify.combined_shells(verify.ROOT, archive=Path(tmp))
            self.assertEqual(bad["status"], "unverified")
            self.assertIn("error", bad)

    def test_device_replay_requires_all_ticks_and_matching_fingerprint(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "run").mkdir()
            (root / "run.log").write_text("", encoding="utf-8")
            fp = "a" * 16
            summary = dict(failed=0, passed=13, performanceStatus="blocked",
                           performance=dict(sampleStatus="complete"))
            replay = dict(rc=0, fingerprint=fp, trace=[fp] * 140)
            report = dict(summary, headless_fp=fp, web_result=dict(replay=replay))
            path = root / "run/device_report.json"
            verify.save(path, report)
            verify.suite_metrics("device", root)
            for change in (dict(fingerprint="b" * 16), dict(trace=[fp] * 139), dict(rc=1)):
                verify.save(path, dict(report, web_result=dict(replay=dict(replay, **change))))
                with self.assertRaises(ValueError):
                    verify.suite_metrics("device", root)
            final = dict(summary, final02_bundle_swap_exit=0, final03_endurance=dict(replayFp=fp),
                         final01_profiles=dict(core_probe_webgl2=dict(raw_bytes=120, gzip_bytes=80)))
            path = root / "run/final_device_report.json"
            verify.save(path, final)
            verify.suite_metrics("final_device", root)
            for field in ("final03_endurance", "final01_profiles"):
                verify.save(path, dict(final, **{field: {}}))
                with self.assertRaises(ValueError):
                    verify.suite_metrics("final_device", root)

    def test_android_apk_suite_does_not_clear_physical_device_gap(self):
        self.assertIn("android", verify.SUITES)
        mobile = [g for g in verify.hardware_gaps() if g["host"] == "Physical mobile browser"]
        self.assertTrue(mobile)
        self.assertTrue(all(g["status"] == verify.MISSING for g in mobile))

    def test_ci_tier_annotations_and_cumulative_filtering(self):
        self.assertEqual(set(verify.SUITE_TIERS), set(verify.SUITES))
        self.assertEqual(set(verify.GATE_TIERS), set(verify.GATES))
        self.assertEqual(set(verify.PROFILE_TIERS), set(verify.PROFILES))
        for mapping in (verify.SUITE_TIERS, verify.GATE_TIERS, verify.PROFILE_TIERS):
            for tier in mapping.values():
                self.assertIn(tier, verify.CI_TIERS)

        pr = verify.resolve_active_suites(verify.ROOT, tier="pr")
        nightly = verify.resolve_active_suites(verify.ROOT, tier="nightly")
        release = verify.resolve_active_suites(verify.ROOT, tier="release")
        all_suites = verify.resolve_active_suites(verify.ROOT, tier="all")

        self.assertTrue(set(pr) < set(nightly) < set(release))
        self.assertEqual(release, all_suites)
        self.assertEqual((len(pr), len(nightly), len(all_suites)), (4, 35, 41))
        self.assertEqual(set(pr), {"web_host", "shader_runtime", "entity_handle_compat", "abi_compat"})
        for name in verify.INDUSTRIAL_SUITES:
            self.assertIn(name, release)
            if verify.SUITE_TIERS[name] == "release":
                self.assertNotIn(name, nightly)
            else:
                self.assertIn(name, nightly)
        self.assertNotIn("c41_swap", nightly)
        self.assertIn("c41_swap", release)

        tplan_pr = verify.tier_plan("pr", pr)
        self.assertEqual(set(tplan_pr["gates"]), set(verify.GATES))
        self.assertEqual(set(tplan_pr["profiles"]), set(verify.PROFILES))
        self.assertEqual(tplan_pr["by_tier"]["nightly"]["suites"], [])
        self.assertEqual(tplan_pr["by_tier"]["release"]["suites"], [])

        with self.assertRaises(ValueError):
            verify.resolve_active_suites(verify.ROOT, tier="invalid")

    def test_industrial_suite_validators_enforce_hard_gates(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            # wasm_budget_2d: passes <= 1,200,000 B, rejects > 1,200,000 B
            wb = root / "wasm_budget_2d"
            (wb / "run").mkdir(parents=True)
            (wb / "run.log").write_text("PASS P0_5_WASM_BUDGET_2D\n", encoding="utf-8")
            wb_data = {
                "ok": True,
                "scopeHonesty": {"desktopChromeWebGL2Verified": True, "mobileBrowserWebGL2Verified": False},
                "chrome": {"tier_a": {"ok": True}, "tier_b": {"ok": True}},
                "linkerMaps": {"tier_a": {"totalHits": 0}, "tier_b": {"totalHits": 0}},
                "sizes": {
                    "tier_a": {"withinBudget": True, "wasm": {"brotliBytes": 1000}, "firstLoadBrotliBytes": 373889},
                    "tier_b": {"withinBudget": True, "wasm": {"brotliBytes": 1000}, "firstLoadBrotliBytes": 924423},
                },
            }
            verify.save(wb / "run/summary.json", wb_data)
            self.assertTrue(verify.suite_metrics("wasm_budget_2d", wb)["ok"])
            wb_data["sizes"]["tier_b"]["firstLoadBrotliBytes"] = 1200001
            verify.save(wb / "run/summary.json", wb_data)
            with self.assertRaises(ValueError):
                verify.suite_metrics("wasm_budget_2d", wb)

            # runtime_2d: require both WASM and WebGL2, reject skipped browser checks
            rt = root / "runtime_2d"
            (rt / "run").mkdir(parents=True)
            fixture = runpy.run_path(str(verify.ROOT / "ci/test_verify_clean_build.py"))
            rt_data = fixture["_valid_runtime2d_report"]()
            (rt / "run.log").write_text(fixture["_valid_runtime2d_log"](rt_data), encoding="utf-8")
            verify.save(rt / "run/verify_report.json", rt_data)
            self.assertEqual(verify.suite_metrics("runtime_2d", rt)["shaders"], "PASS")
            for change in (dict(wasmWebGL2Gpu=dict(status="SKIPPED")), dict(wasmTests=dict(status="PASS", suites=0))):
                verify.save(rt / "run/verify_report.json", dict(rt_data, **change))
                with self.assertRaises(ValueError):
                    verify.suite_metrics("runtime_2d", rt)
            rt_data["wasmTests"]["status"] = "FAIL"
            verify.save(rt / "run/verify_report.json", rt_data)
            with self.assertRaises(ValueError):
                verify.suite_metrics("runtime_2d", rt)

    def test_runtime2d_missing_required_child_in_both_report_and_log(self):
        fixture = runpy.run_path(str(verify.ROOT / "ci/test_verify_clean_build.py"))
        data = fixture["_valid_runtime2d_report"]()
        children = data["wasmTests"]["childPrograms"]
        with tempfile.TemporaryDirectory() as tmp:
            rt = Path(tmp)
            (rt / "run").mkdir()

            def read_metrics():
                verify.save(rt / "run/verify_report.json", data)
                (rt / "run.log").write_text(fixture["_valid_runtime2d_log"](data), encoding="utf-8")
                return verify.suite_metrics("runtime_2d", rt)

            self.assertEqual(read_metrics()["shaders"], "PASS")
            # The report and trace agree with each other, but omit a required child.
            required = fixture["_CASES"]["CASES"]
            self.assertIn("nova_offscreen_retire_tests", required)
            self.assertIn("nova_catalog_texture_transaction_tests", required)
            complete = list(children)
            for omitted in required:
                with self.subTest(omitted=omitted):
                    children[:] = [row for row in complete if row["name"] != omitted]
                    with self.assertRaisesRegex(ValueError, "runtime_2d verification failed"):
                        read_metrics()

    def test_outside_batch_classification_zero_uncategorized(self):
        # Every static classification entry must exist on disk and never overlap SUITES.
        suite_paths = set(verify.SUITES.values())
        for rel, (cat, rationale) in verify.OUTSIDE_BATCH_CLASSIFICATION.items():
            self.assertNotIn(rel, suite_paths, f"overlap between SUITES and OUTSIDE_BATCH_CLASSIFICATION: {rel}")
            self.assertIn(cat, verify.OUTSIDE_BATCH_CATEGORIES)
            self.assertNotEqual(cat, "uncategorized")
            self.assertTrue(bool(rationale.strip()))
            self.assertTrue((verify.ROOT / rel).is_file(), f"stale OUTSIDE_BATCH_CLASSIFICATION path: {rel}")

        frozen = verify.inventory(verify.ROOT)
        for tier in verify.TIER_CHOICES:
            with self.subTest(tier=tier):
                active = verify.resolve_active_suites(verify.ROOT, tier=tier)
                inv = verify.suite_inventory(frozen, active, [], tier=tier)
                self.assertEqual(inv["counts"]["missing_script"], 0)
                self.assertEqual(inv["uncategorized"], 0, f"uncategorized scripts: {inv['uncategorized_scripts']}")
                self.assertEqual(inv["uncategorized_scripts"], [])
                self.assertEqual(sum(inv["outside_batch_counts"].values()), inv["counts"]["outside_batch"])

        # Negative control: an unknown verify*.py must be flagged as uncategorized == 1.
        synthetic = dict(frozen)
        synthetic["tests/unknown_unregistered/verify.py"] = "deadbeef"
        inv_bad = verify.suite_inventory(synthetic, verify.SUITES, [], tier="all")
        self.assertEqual(inv_bad["uncategorized"], 1)
        self.assertEqual(inv_bad["uncategorized_scripts"], ["tests/unknown_unregistered/verify.py"])

    def test_inventory_discovers_new_siblings_without_inheriting_classification(self):
        known = {
            "tests/harden_kernel/verify_fixed_step.py": "legacy_or_manual_probe",
            "tests/reload_dascript/verify_web_reload.py": "device_or_external_blocked",
            "tests/presentation/integration/verify_property_frames.py": "legacy_or_manual_probe",
            "ci/library/verify_host.py": "device_or_external_blocked",
            "ci/library/verify_game.py": "device_or_external_blocked",
            "tests/refactor/acceptance/placement/verify_intent.py": "device_or_external_blocked",
            "tests/refactor/consumer/reopen/verify.py": "device_or_external_blocked",
            "tests/refactor/edits/verify_merge.py": "device_or_external_blocked",
            "tests/refactor/targets/ios/handoff/verify.py": "device_or_external_blocked",
            "tests/refactor/targets/web/verify.py": "device_or_external_blocked",
            "tests/refactor/targets/web/verify_mobile.py": "device_or_external_blocked",
            "tools/authoring/verify.py": "legacy_or_manual_probe",
            "tests/library/starfall/flight/verify.py": "device_or_external_blocked",
            "tests/library/language/desktop/verify_changes.py": "legacy_or_manual_probe",
            "tests/library/language/web/verify.py": "device_or_external_blocked",
            "tests/library/platform/android/repeat/verify_repeat.py": "device_or_external_blocked",
            "tests/library/platform/android/runtime_provenance/verify.py": "device_or_external_blocked",
            "tests/library/platform/android/verify_vulkan_caps.py": "device_or_external_blocked",
            "tests/library/platform/windows/runtime_provenance/verify.py": "device_or_external_blocked",
            "tests/library/platform/windows/verify.py": "device_or_external_blocked",
            "tests/library/resources/graphics/verify.py": "device_or_external_blocked",
            "tests/library/trace/verify.py": "device_or_external_blocked",
            "tests/library/trace/updates/verify.py": "device_or_external_blocked",
        }
        frozen = dict.fromkeys([*verify.SUITES.values(), *known], "a" * 64)
        for ignored in ("tests/final-review/verify.py", "tests/harden_kernel/test_step.py"):
            frozen[ignored] = "b" * 64
        unknown = [
            "ci/library/verify_game_extra.py",
            "tests/refactor/targets/web/verify_future.py",
            "tools/authoring/verify_extra.py",
            "tests/library/starfall/flight/verify_extra.py",
            "tests/library/starport/verify.py",
            "tests/harden_kernel/verify_fixed_step_v2.py",
            "tests/reload_dascript/new_target/verify.py",
            "tests/reload_dascript/verify_web_reload_extra.py",
            "tests/presentation/integration/verify_property_frames_extra.py",
            "tests/library/language/desktop/verify_changes_extra.py",
            "tests/library/platform/android/repeat/verify_future.py",
            "tests/library/platform/android/runtime_provenance/verify_future.py",
            "tests/library/platform/android/verify_vulkan_caps_extra.py",
            "tests/library/platform/windows/runtime_provenance/verify_future.py",
            "tests/library/platform/windows/verify_future.py",
            "tests/library/platform/web/verify.py",
            "tests/library/trace/updates/verify_future.py",
            "tests/library/trace/other_profile/verify.py",
        ]
        for tier in verify.TIER_CHOICES:
            with self.subTest(tier=tier):
                active = verify.resolve_active_suites(verify.ROOT, tier=tier)
                audit = dict(ci=dict(ok=True), standalone_suites=[])
                before = verify.suite_inventory(frozen, active, [], tier=tier)
                self.assertEqual(before["discovered"], len(verify.SUITES) + len(known))
                self.assertEqual({row["script"]: row["outside_category"] for row in before["rows"]
                                  if row["script"] in known and row["state"] == "outside_batch"}, known)
                self.assertTrue(verify.inventory_complete(dict(audit, suite_inventory=before)))
                after = verify.suite_inventory(frozen | dict.fromkeys(unknown, "c" * 64), active, [], tier=tier)
                self.assertEqual(after["uncategorized_scripts"], sorted(unknown))
                self.assertEqual(after["uncategorized"], len(unknown))
                self.assertFalse(verify.inventory_complete(dict(audit, suite_inventory=after)))

    def test_inventory_checks_sources_without_substituting_for_a_run(self):
        audit = {
            "ci": {"ok": True},
            "suite_inventory": {"counts": {"missing_script": 0}, "uncategorized": 0, "missing_required": [],
                                "required": 4, "selected": 4},
            "standalone_suites": [dict(name="separate", entry_exists=True, evidence_exists=True,
                                       status="not_run", detail="requires current run")],
            "combined_shells": {"status": "unverified"},
            "c41_swap": {"history": "unverified"},
        }
        self.assertTrue(verify.inventory_complete(audit))
        check = verify.evaluate_gates(True, audit, gate_mode="engineering", inventory_only=True)
        self.assertEqual(check["exit_code"], 0)
        self.assertEqual(check["engineering_regression_gate"], "not_run")
        self.assertEqual(check["product_release_gate"], "blocked")
        for field in ("entry_exists", "evidence_exists"):
            bad = copy.deepcopy(audit)
            bad["standalone_suites"][0][field] = False
            self.assertFalse(verify.inventory_complete(bad))
        audit["suite_inventory"]["uncategorized"] = 1
        self.assertFalse(verify.inventory_complete(audit))

    def test_inventory_does_not_read_archives_or_claim_execution(self):
        frozen = {"docs/roadmap.md": "sha"}
        with mock.patch.object(verify, "combined_shells", side_effect=AssertionError), \
             mock.patch.object(verify, "historical_modules", side_effect=AssertionError), \
             mock.patch.object(verify, "c41_evidence", side_effect=AssertionError):
            audit = verify.ledger(verify.ROOT, [], frozen, inventory_only=True)
        self.assertEqual(audit["combined_shells"]["status"], "not_run")
        self.assertEqual(audit["c41_swap"]["history"], "not_run")
        self.assertFalse(verify.inventory_complete(audit))

    def test_dual_gate_mode_engineering_vs_release_fail_closed(self):
        blocked_audit = {
            "ci": {"ok": True},
            "suite_inventory": {"counts": {"missing_script": 0}, "uncategorized": 0, "missing_required": [],
                                "required": 4, "selected": 4},
            "gates": [{"metric": "cold starts", "status": "unverified", "reason": "no mobile browser"}],
            "hardware": verify.hardware_gaps(),
            "combined_shells": {"status": "verified_with_gaps", "physical_wechat": "unverified"},
            "c41_swap": {"history": "pass_chrome_only", "physical_wechat": "unverified"},
            "status": "blocked",
        }
        empty = verify.evaluate_gates(True, blocked_audit, "release")
        self.assertEqual(empty["engineering_regression_gate"], "not_run")
        self.assertEqual(empty["product_release_gate"], "blocked")
        self.assertEqual(empty["exit_code"], 2)
        blocked_audit["suite_inventory"]["counts"]["pass"] = 4
        eng_pass = verify.evaluate_gates(True, blocked_audit, gate_mode="engineering", inventory_only=False)
        self.assertEqual(eng_pass["engineering_regression_gate"], "pass")
        self.assertEqual(eng_pass["product_release_gate"], "blocked")
        self.assertEqual(eng_pass["exit_code"], 0)
        self.assertGreater(eng_pass["release_blocker_count"], 0)

        rel_blocked = verify.evaluate_gates(True, blocked_audit, gate_mode="release", inventory_only=False)
        self.assertEqual(rel_blocked["engineering_regression_gate"], "pass")
        self.assertEqual(rel_blocked["product_release_gate"], "blocked")
        self.assertEqual(rel_blocked["exit_code"], 2)

        eng_fail = verify.evaluate_gates(False, blocked_audit, gate_mode="engineering", inventory_only=False)
        self.assertEqual(eng_fail["engineering_regression_gate"], "fail")
        self.assertEqual(eng_fail["product_release_gate"], "fail")
        self.assertEqual(eng_fail["exit_code"], 1)

        rel_fail = verify.evaluate_gates(False, blocked_audit, gate_mode="release", inventory_only=False)
        self.assertEqual(rel_fail["engineering_regression_gate"], "fail")
        self.assertEqual(rel_fail["product_release_gate"], "fail")
        self.assertEqual(rel_fail["exit_code"], 1)

        # Independent approval is possible for a complete, single-artifact
        # Web record even when no former mini-game records exist.
        package = "b" * 64
        inv = verify.suite_inventory({path: "a" * 64 for path in verify.SUITES.values()}, verify.SUITES,
                                     [dict(name=n, status="pass") for n in verify.SUITES], tier="release")
        identity = dict(revision="r1", batch_id="batch1")
        approved_audit = {
            **identity,
            "ci": {"ok": True},
            "suite_inventory": inv,
            "standalone_suites": [dict(name=n, status="pass") for n in verify.SEPARATE_EVIDENCE_SUITES],
            "gates": [dict(metric=m, status="pass", measured=1, artifact_sha256=package, **identity) for m in verify.PRODUCT_REQUIREMENTS],
            "web_artifact_sha256": package,
            "hardware": [dict(h, status="pass", measured=1, artifact_sha256=package, **identity) for h in verify.hardware_gaps()],
            "status": "approved",
        }
        for value in (False, True, "  ", [], {}, float("nan"), float("inf"), [None], {"x": " "}):
            for section in ("hardware", "gates"):
                with self.subTest(value=value, section=section):
                    invalid = copy.deepcopy(approved_audit)
                    invalid[section][0]["measured"] = value
                    self.assertEqual(verify.evaluate_gates(True, invalid, "release")["exit_code"], 2)
        for field, value in (("batch_id", "  "), ("revision", True)):
            invalid = copy.deepcopy(approved_audit)
            for record in (invalid, *invalid["gates"], *invalid["hardware"]):
                record[field] = value
            self.assertEqual(verify.evaluate_gates(True, invalid, "release")["exit_code"], 2)
        for field in ("fail", "not_run"):
            invalid = copy.deepcopy(approved_audit)
            invalid["suite_inventory"]["counts"][field] = 1
            self.assertEqual(verify.evaluate_gates(True, invalid, "release")["exit_code"], 1)
        for mutate in (lambda d: d.update(status=True),
                       lambda d: d.update(status="unreviewed"),
                       lambda d: d.update(status=" approved "),
                       lambda d: d["suite_inventory"].update(required=1),
                       lambda d: d["suite_inventory"]["rows"][0].update(name="other"),
                       lambda d: d["suite_inventory"]["rows"][0].update(sha256=None),
                       lambda d: d["suite_inventory"]["rows"].append(dict(d["suite_inventory"]["rows"][0], state="fail")),
                       lambda d: d["suite_inventory"]["counts"].update(outside_batch=1)):
            with self.subTest(mutation=mutate):
                invalid = copy.deepcopy(approved_audit)
                mutate(invalid)
                self.assertEqual(verify.evaluate_gates(True, invalid, "release")["exit_code"], 2)
        valid = copy.deepcopy(approved_audit)
        valid["hardware"][0]["measured"] = {"missed": 0, "times_ms": [2, 3.5]}
        self.assertEqual(verify.evaluate_gates(True, valid, "release")["exit_code"], 0)
        for mutate in (lambda d: d.pop("status"), lambda d: d.pop("web_artifact_sha256"),
                       lambda d: d["suite_inventory"].update(tier="nightly"),
                       lambda d: d["suite_inventory"]["rows"].pop(),
                       lambda d: d["gates"].clear(), lambda d: d["gates"].pop(0),
                       lambda d: d["standalone_suites"].append(dict(name="unexpected", status="pass")),
                       lambda d: d["gates"][0].update(measured=None),
                       lambda d: d["hardware"][-1].update(batch_id="earlier"),
                       lambda d: d["gates"][0].update(revision="other"),
                       lambda d: d["gates"].remove(next(g for g in d["gates"] if g["metric"] == "release review")),
                       lambda d: d["gates"].remove(next(g for g in d["gates"] if g["metric"] == "independent authors and blind repair")),
                       lambda d: d["gates"][0].update(artifact_sha256="d" * 64),
                       lambda d: d["hardware"].pop(), lambda d: d["hardware"].clear(),
                       lambda d: d["hardware"][-1].update(artifact_sha256="c" * 64),
                       lambda d: d["hardware"][-1].update(host="Desktop browser"),
                       lambda d: d["hardware"][-1].update(measured=None)):
            invalid = copy.deepcopy(approved_audit)
            mutate(invalid)
            self.assertEqual(verify.evaluate_gates(True, invalid, "release")["exit_code"], 2)
        rel_approved = verify.evaluate_gates(True, approved_audit, gate_mode="release", inventory_only=False)
        self.assertEqual(rel_approved["engineering_regression_gate"], "pass")
        self.assertEqual(rel_approved["product_release_gate"], "approved")
        self.assertEqual(rel_approved["release_blocker_count"], 0)
        self.assertEqual(rel_approved["exit_code"], 0)

        # Inventory-only can NEVER approve a release even if audit had zero blockers.
        rel_inv_only = verify.evaluate_gates(True, approved_audit, gate_mode="release", inventory_only=True)
        self.assertEqual(rel_inv_only["engineering_regression_gate"], "not_run")
        self.assertEqual(rel_inv_only["product_release_gate"], "blocked")
        self.assertEqual(rel_inv_only["exit_code"], 2)

        # End-to-end CLI main() check for --gate-mode engineering (exit 0) vs release (fail-closed exit 2).
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            fake_root = base / "ws/ge"
            fake_root.mkdir(parents=True)
            out_eng = base / "out_eng"
            out_rel = base / "out_rel"
            fake_audit = {
                "ci": dict(ok=True, selected=[], performance={}, ctest=[],
                           runtime2d_suites=28, window_profiles=verify.WINDOW_PROFILES, errors=[]),
                "suite_inventory": {
                    "missing_required": [], "required": 41,
                    "scope": "test",
                    "tier": "all",
                    "counts": {"pass": 0, "fail": 0, "not_run": 0, "outside_batch": 0, "missing_script": 0},
                    "tier_counts": {},
                    "outside_batch_counts": {c: 0 for c in verify.OUTSIDE_BATCH_CATEGORIES},
                    "unregistered_outside_counts": {c: 0 for c in verify.OUTSIDE_BATCH_CATEGORIES},
                    "uncategorized": 0,
                    "uncategorized_scripts": [],
                    "selected": 41,
                    "discovered": 41,
                    "rows": [],
                },
                "combined_shells": {"status": "verified_with_gaps", "physical_wechat": "unverified", "cells": []},
                "c41_swap": {"history": "pass_chrome_only", "current_batch": "unverified", "physical_wechat": "unverified"},
                "historical_modules": [],
                "gates": [{"metric": "cold starts", "target": "<1500 ms", "reason": "no mobile browser", "status": "unverified"}],
                "hardware": verify.hardware_gaps(),
                "wasm_sanitizers": {},
                "standalone_suites": [],
                "evidence": {},
                "status": "blocked",
            }
            buf_eng, buf_rel = io.StringIO(), io.StringIO()
            with mock.patch.object(verify, "ROOT", fake_root), \
                 mock.patch.object(verify, "resolve_active_suites", return_value={}), \
                 mock.patch.object(verify, "inventory", return_value={"docs/roadmap.md": "abc"}), \
                 mock.patch.object(verify, "ledger", return_value=fake_audit):
                with contextlib.redirect_stdout(buf_eng), \
                     mock.patch.object(sys, "argv", ["verify.py", "--inventory-only", "--gate-mode", "engineering", "--output", str(out_eng)]):
                    rc_eng = verify.main()
                with contextlib.redirect_stdout(buf_rel), \
                     mock.patch.object(sys, "argv", ["verify.py", "--inventory-only", "--gate-mode", "release", "--output", str(out_rel)]):
                    rc_rel = verify.main()

            self.assertEqual(rc_eng, 0)
            self.assertEqual(rc_rel, 2)
            self.assertIn("product_release_gate=BLOCKED", buf_eng.getvalue())
            self.assertIn("exit_code=0", buf_eng.getvalue())
            self.assertIn("product_release_gate=BLOCKED", buf_rel.getvalue())
            self.assertIn("exit_code=2", buf_rel.getvalue())
            eng_json = json.loads((out_eng / "inventory.json").read_text(encoding="utf-8"))
            rel_json = json.loads((out_rel / "inventory.json").read_text(encoding="utf-8"))
            self.assertEqual(eng_json["product_release_gate"], "blocked")
            self.assertEqual(eng_json["exit_code"], 0)
            self.assertEqual(rel_json["product_release_gate"], "blocked")
            self.assertEqual(rel_json["exit_code"], 2)
            eng_md = (out_eng / "inventory.md").read_text(encoding="utf-8")
            self.assertIn("product_release_gate=BLOCKED", eng_md)
            self.assertIn("## Dual-Gate Verdict", eng_md)
            self.assertIn("Runtime2D historical minimum of 28 in-process suites", eng_md)
            self.assertNotIn("Runtime2D executed", eng_md)
            fixture = runpy.run_path(str(verify.ROOT / "ci/test_verify_clean_build.py"))
            runtime = dict(name="runtime_2d", status="pass", commands=[], metrics=fixture["_valid_runtime2d_report"]())
            batch = dict(eng_json, scope="engineering", results=[runtime])
            cases = fixture["_CASES"]
            suites = len(cases["REQUIRED_SUITES"])
            children = len(cases["CASES"])
            wasm = runtime["metrics"]["wasmTests"]
            self.assertEqual(wasm["inProcessCases"], list(cases["REQUIRED_SUITES"]))
            self.assertEqual([row["name"] for row in wasm["childPrograms"]], list(cases["CASES"]))
            self.assertIn(f"Runtime2D executed {suites} in-process suites and {children} separate child programs",
                          verify.markdown(batch))
            wasm["inProcessCases"].append("TestFutureExtension")
            wasm["suites"] += 1
            self.assertIn(f"Runtime2D executed {suites + 1} in-process suites and {children} separate child programs",
                          verify.markdown(batch))
            wasm["childPrograms"].append(dict(wasm["childPrograms"][-1], name="future_program"))
            self.assertIn(f"Runtime2D executed {suites + 1} in-process suites and {children + 1} separate child programs",
                          verify.markdown(batch))
            runtime["status"] = "fail"
            self.assertNotIn("Runtime2D executed", verify.markdown(batch))


class ArchiveTests(unittest.TestCase):
    """Synthetic PR batch exercising the production readers, including all 30 JUnit entries."""

    def make_archive(self, out, vendor=None):
        out.mkdir()
        active = verify.resolve_active_suites(verify.ROOT, tier="pr")
        plan = verify.tier_plan("pr", active)
        names = [*verify.GATES, *active, *verify.PROFILES]
        frozen = {p: "a" * 64 for p in verify.SUITES.values()}
        frozen["docs/roadmap.md"] = "b" * 64
        for folders in verify.EVIDENCE.values():
            frozen.update({f"{p}/evidence.md": "c" * 64 for p in folders.split()})
        revision = verify.sha256(json.dumps(frozen, sort_keys=True).encode()).hexdigest()
        identity = dict(revision=revision, batch_id="test")
        verify.save(out / "inputs.json", dict(revision=revision, relocated=frozen))
        batch = dict(**identity, tier="pr", tier_plan=plan, expected=names, extra=[])
        if vendor:
            env = dict(NOVA_DAS_CACHE_DIR=str(vendor))
            batch["vendor_lock"] = verify.freeze_vendor_lock(out, vendor / "artifacts.json", env)
        verify.save(out / "plan.json", batch)
        logs = dict(docs="OK 1 documents", shader_runtime="ALL PASS:", entity_handle_compat="RESULT: PASS",
                    web_host="PASS WEB_HOST runtime-2d backend=WebGL2 lifecycle=ok input=ok shutdown=ok ime=ok")
        rows = []
        for name in names:
            if name == "wasm_budget_2d":
                with mock.patch.object(verify, "command", self.budget_command):
                    row = verify.execute(name, verify.ROOT, out, revision, "test", env, out / "em")
                self.assertEqual(row["status"], "pass", row)
                rows.append(row)
                continue
            folder = out / name
            folder.mkdir()
            commands = []
            for step in verify.ROOT_STEPS if name in verify.PROFILES else ("run",):
                path = folder / (step + ".log")
                path.write_text(logs.get(name, "Ran 1 test in 0.1s\n\nOK\n"), encoding="utf-8")
                commands.append(dict(step=step, log=path.relative_to(out).as_posix(),
                                     exit_code=0, sha256=verify.digest(path)))
            if name in verify.PROFILES:
                keys = ["HEADLESS", "RENDERING", *(o + "_TESTS" for o in verify.TEST_OPTIONS)]
                (folder / "CMakeCache.txt").write_text("BUILD_TESTING:BOOL=ON\n" + "".join(
                    f"NOVA_BUILD_{k}:BOOL=ON\n" for k in keys))
                for file in (*verify.REQUIRED_LIBS, "linked.wasm"):
                    (folder / file).write_bytes(b"fixture")
                xml = ET.Element("testsuite")
                for case in runpy.run_path(str(verify.ROOT / "ci/check_ctest.py"))["expected_tests"]():
                    ET.SubElement(xml, "testcase", name=case, status="run")
                ET.ElementTree(xml).write(folder / "ctest.xml")
                metrics = verify.build_inventory(folder, name)
                metrics["ctest"] = verify.ctest_metrics(verify.ROOT, folder, name)
            else:
                if name in active:
                    self.suite_data(folder / "run", name)
                metrics = verify.suite_metrics(name, folder)
            row = dict(**identity, name=name, status="pass", metrics=metrics, commands=commands)
            verify.save(folder / "audit.json", row)
            rows.append(row)
        ledger = verify.ledger(verify.ROOT, rows, frozen, active, "pr", inventory_only=True)
        ledger.update(identity)
        files = verify.archive_inputs(out)
        self.assertTrue(verify.batch_gate(names, rows, revision, "test", out, evidence_files=files))
        report = dict(**identity, results=rows, tier_plan=plan, tier="pr", ledger=ledger,
                      frozen_changes=[], engineering_regression_gate="pass", evidence_files=files)
        verify.save(out / "budget_audit.json", report)
        return report

    def budget_command(self, folder, step, argv, cwd, env):
        self.assertEqual(argv[-2:], ["--vendor-lock", env["NOVA_VENDOR_LOCK"]])
        self.assertEqual(env["NOVA_DAS_CACHE"], env["NOVA_DAS_CACHE_DIR"])
        path = Path(argv[-1])
        self.assertEqual(path, folder.parent / verify.VENDOR_LOCK)
        deps = dict(verify.read(path), archivePinMode=f"vendor-lock:{path.name}")
        tiers = ("tier_a", "tier_b")
        data = dict(ok=True, dependencies=deps,
                    scopeHonesty=dict(desktopChromeWebGL2Verified=True, mobileBrowserWebGL2Verified=False),
                    chrome={t: dict(ok=True) for t in tiers}, linkerMaps={t: dict(totalHits=0) for t in tiers},
                    sizes={t: dict(withinBudget=True, wasm=dict(brotliBytes=100), firstLoadBrotliBytes=200)
                           for t in tiers})
        (folder / "run").mkdir()
        verify.save(folder / "run/summary.json", data)
        log = folder / "run.log"
        log.write_text("PASS P0_5_WASM_BUDGET_2D\n")
        return dict(step=step, argv=list(map(str, argv)), log=log.relative_to(folder.parent).as_posix(),
                    exit_code=0, sha256=verify.digest(log))

    def make_vendor(self, vendor):
        reader = runpy.run_path(str(verify.ROOT / "scripts/nova_vendor_lock.py"))
        artifacts = {reader["HOST_KEY"]: vendor / "native/nova_daslang_host.exe"}
        for name, key in reader["WASM_KEYS"].items():
            artifacts[key] = vendor / ("wasm" if "nano" in name else "restore") / name
        for key, path in artifacts.items():
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(key.encode())
        verify.save(vendor / "artifacts.json", {k: verify.digest(p) for k, p in artifacts.items()})

    def test_vendor_lock_freeze_rejects_partial_and_wrong_hash(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            vendor = root / "vendor"
            self.make_vendor(vendor)
            path = vendor / "artifacts.json"
            pins = verify.read(path)
            for record in ({}, dict(pins, libNanoWasmSha256="0" * 64)):
                verify.save(path, record)
                with self.assertRaises(ValueError):
                    verify.freeze_vendor_lock(root, path, dict(NOVA_DAS_CACHE=str(vendor)))

    @mock.patch.dict(verify.SUITE_TIERS, shader_runtime="nightly", wasm_budget_2d="pr")
    def test_locked_batch_is_portable_and_checks_all_five_measurements(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            vendor = root / "vendor"
            self.make_vendor(vendor)
            report = self.make_archive(root / "batch", vendor)
            out = (root / "batch").rename(root / "moved")
            vendor.rename(root / "offline")
            self.assertEqual(verify.verify_archive_readback(out)["verified"], 9)
            lock = out / verify.VENDOR_LOCK
            self.assertEqual(report["evidence_files"][lock.name], verify.digest(lock))
            row = next(r for r in report["results"] if r["name"] == "wasm_budget_2d")
            command = row["commands"][0]
            for key in verify.read(lock):
                metrics = copy.deepcopy(row["metrics"])
                metrics["dependencies"][key] = "0" * 64
                with self.assertRaisesRegex(ValueError, "measured dependencies"):
                    verify.check_budget_lock(out, command, metrics)
            with self.assertRaisesRegex(ValueError, "vendor lock command"):
                verify.check_budget_lock(out, dict(argv=command["argv"][:-2]), row["metrics"])
            for rel in (lock.name, "inputs.json", "plan.json"):
                path = out / rel
                raw = path.read_bytes()
                if path == lock:
                    path.write_bytes(raw + b" ")
                else:
                    data = verify.read(path)
                    del data["vendor_lock"]
                    verify.save(path, data)
                with self.assertRaisesRegex(ValueError, "vendor lock mismatch"):
                    verify.verify_archive_readback(out)
                path.write_bytes(raw)
            lock.unlink()
            with self.assertRaises(OSError):
                verify.verify_archive_readback(out)

    def suite_data(self, run, name):
        run.mkdir()
        if name == "web_host":
            trace = dict.fromkeys(("lifecycle", "input", "ime", "surface", "identity", "shutdown"), "ok")
            check = dict(buildId="test", compiled=True, browserExecuted=True, physicalDeviceExecuted=False, trace=trace)
            verify.save(run / "verification.json", dict(passed=True, checks=[check]))
        elif name == "entity_handle_compat":
            outputs = {k: dict(deterministic=True, wasm32=True)
                       for k in ("live_bridge", "compat_core", "scene_interop", "reflection_interop")}
            verify.save(run / "summary.json", dict(outputs=outputs, failed=0, passed=1, total=1))
        elif name == "abi_compat":
            summary = dict(cases=1, checks=1, failed_cases=0, failures=0)
            targets = {k: dict(exit=0, summary=summary) for k in ("wasm32_release", "wasm32_asan", "wasm32_ubsan")}
            verify.save(run / "verification_summary.json",
                        dict(targets=targets, result="PASS", check_docs_exit=0, scripts_unittests_exit=0))
        elif name == "shader_runtime":
            builds = {k: dict(wasm=True, sanitizer=k.partition("_")[2])
                      for k in ("wasm", "wasm_address", "wasm_undefined")}
            configs = {k: dict(checks=1, failures=0, leaks=0, digest="d", stdout_sha256="h") for k in builds}
            suite = dict(parity_byte_identical=True, parity_digest="d", parity_stdout_sha256="h", configs=configs)
            modes = {k: dict(status="LIVE", defect_exit=1, clean_exit=0, diagnostic=k)
                     for k in ("address", "undefined")}
            modes["leak"] = dict(status="LIVE", defect_exit=1, diagnostic="LeakSanitizer: detected memory leaks")
            verify.save(run / "summary.json", dict(builds=builds, suite=suite,
                                                   sanitizer_selfcheck=dict(emscripten_wasm32=modes)))

    def test_archive_is_portable_and_fails_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            original = Path(tmp) / "original"
            report = self.make_archive(original)
            out = original.rename(Path(tmp) / "moved")
            self.assertEqual(verify.verify_archive_readback(out)["verified"], 9)
            for rel in ("plan.json", "inputs.json", "docs/run.log", "scripts/audit.json",
                        "shader_runtime/run/summary.json", "wasm-2d/ctest.xml",
                        *(f"wasm-2d/{lib}" for lib in verify.REQUIRED_LIBS)):
                with self.subTest(rel=rel):
                    self.assertIn(rel, report["evidence_files"])
                    path = out / rel
                    raw = path.read_bytes()
                    path.unlink()
                    with self.assertRaises((ValueError, OSError)) as rejected:
                        verify.verify_archive_readback(out)
                    if rel.endswith(".a"):
                        self.assertIn(f"missing=['{rel}']", str(rejected.exception))
                    path.write_bytes(raw)
            summary = out / "shader_runtime/run/summary.json"
            summary.write_bytes(summary.read_bytes() + b" ")
            with self.assertRaisesRegex(ValueError, "shader_runtime"):
                verify.verify_archive_readback(out)
            summary.write_bytes(summary.read_bytes()[:-1])
            for mutate in (lambda r: r["results"].pop(), lambda r: r["results"][0].update(batch_id="other"),
                           lambda r: r["evidence_files"].pop("wasm-2d/ctest.xml"),
                           lambda r: r["ledger"].update(evidence={}),
                           lambda r: r.update(frozen_changes=["source"]), lambda r: r.update(tier="release"),
                           lambda r: r.update(product_release_gate="approved")):
                invalid = copy.deepcopy(report)
                mutate(invalid)
                verify.save(out / "budget_audit.json", invalid)
                with self.assertRaises(ValueError):
                    verify.verify_archive_readback(out)

    def test_archive_checks_release_summary_against_ledger(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "batch"
            report = self.make_archive(out)
            gates = verify.evaluate_gates(True, report["ledger"], "release")
            report.update(status="blocked", product_release_gate="blocked", gate_mode="release",
                          gates=gates, exit_code=2, local_regression="pass")
            verify.save(out / "budget_audit.json", report)
            self.assertEqual(verify.verify_archive_readback(out)["verified"], 9)
            for mutate in (lambda r: r.update(status="approved"),
                           lambda r: r.update(exit_code=0),
                           lambda r: r.update(local_regression="fail"),
                           lambda r: r.pop("gates"),
                           lambda r: r.pop("status"),
                           lambda r: r["gates"].update(release_blockers=[], release_blocker_count=0),
                           lambda r: r["ledger"].update(status="approved"),
                           lambda r: r["gates"].update(gate_mode="engineering")):
                with self.subTest(mutation=mutate):
                    invalid = copy.deepcopy(report)
                    mutate(invalid)
                    verify.save(out / "budget_audit.json", invalid)
                    with self.assertRaises(ValueError):
                        verify.verify_archive_readback(out)

    def test_prune_unreferenced_preserves_checked_artifacts_and_passes_readback(self):
        with tempfile.TemporaryDirectory() as tmp:
            original = Path(tmp) / "batch"
            report = self.make_archive(original)
            (original / "budget_audit.md").write_text("# audit\n", encoding="utf-8")
            # Populate typical temporary scratch outputs that post-run cleanup may prune.
            scratch = [
                original / "cache/wasm-2d/sysroot.a",
                original / "s/ge/README.md",
                original / "wasm-2d/CMakeFiles/nova_rhi.dir/device.cpp.o",
                original / "shader_runtime/run/build/temp.obj",
                original / "stray_temp.log",
            ]
            for path in scratch:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(b"scratch")

            stats = verify.prune_unreferenced_artifacts(original, report)
            self.assertEqual(stats["removed_files"], len(scratch))
            self.assertGreater(stats["removed_dirs"], 0)
            self.assertEqual(stats["kept_files"], len(report["evidence_files"]) + 2)
            for path in scratch:
                self.assertFalse(path.exists(), f"scratch file was not pruned: {path}")
            for rel in report["evidence_files"]:
                self.assertTrue((original / rel).is_file(), f"protected artifact deleted: {rel}")
            self.assertTrue((original / "budget_audit.json").is_file())
            self.assertTrue((original / "budget_audit.md").is_file())

            moved = original.rename(Path(tmp) / "moved_pruned")
            summary = verify.verify_archive_readback(moved)
            self.assertEqual(summary["verified"], 9)
            self.assertEqual(summary["files"], len(report["evidence_files"]))

    def test_p1_02_five_artifact_classes_tracked_and_protected(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "p102"
            out.mkdir()
            verify.save(out / "inputs.json", {"revision": "r", "relocated": {}})
            verify.save(out / "plan.json", {"revision": "r", "batch_id": "b1", "expected": []})
            evidence_files = verify.archive_inputs(out)

            # 1. rhi/artifacts/diff_report.json
            rhi = out / "rhi"
            (rhi / "artifacts").mkdir(parents=True)
            (rhi / "run.log").write_text("ok\n", encoding="utf-8")
            verify.save(rhi / "artifacts/diff_report.json", {"comparisons": [{"passed": True}]})
            verify.save(rhi / "verification_summary.json",
                        dict(result="PASS", failures=[], check_docs_exit=0, scripts_unittest_exit=0,
                             conf04=dict(stress=dict(null={}, webgl2={}))))
            rhi_row = dict(name="rhi", revision="r", batch_id="b1", status="pass",
                           commands=[dict(step="run", log="rhi/run.log", exit_code=0, sha256=verify.digest(rhi / "run.log"))],
                           metrics=verify.suite_metrics("rhi", rhi))
            verify.save(rhi / "audit.json", rhi_row)

            # 2. fuzz04/wasm/recovery.log
            fuzz = out / "fuzz04"
            (fuzz / "wasm").mkdir(parents=True)
            (fuzz / "run.log").write_text("ok\n", encoding="utf-8")
            (fuzz / "wasm/recovery.log").write_text("RECOVER reload tick=9 bindings=2 signals=1 unchanged=1\n", encoding="utf-8")
            verify.save(fuzz / "summary.json", dict(archives={"wasm": "a"}, median_us={"wasm": [1]}))
            fuzz_row = dict(name="fuzz04", revision="r", batch_id="b1", status="pass",
                            commands=[dict(step="run", log="fuzz04/run.log", exit_code=0, sha256=verify.digest(fuzz / "run.log"))],
                            metrics=verify.suite_metrics("fuzz04", fuzz))
            verify.save(fuzz / "audit.json", fuzz_row)

            # 3 & 4. rhi_gles3 and vulkan_android dual-ABI probes
            ndk_rows = []
            import android_ndk
            for name in ("rhi_gles3", "vulkan_android"):
                folder = out / name
                run_dir = folder / "run"
                run_dir.mkdir(parents=True)
                log_text = f"RESULT PASS {name} {len(android_ndk.EXPECTED)}/{len(android_ndk.EXPECTED)}\n"
                (folder / "run.log").write_text(log_text, encoding="utf-8")
                probe = android_ndk.SUITES[name][3]
                artifacts = {}
                for abi in android_ndk.ABIS:
                    so = run_dir / f"android-{abi}/lib{probe}.so"
                    so.parent.mkdir(parents=True)
                    so.write_bytes(f"{name}-{abi}".encode())
                    artifacts[abi] = verify.digest(so)
                    # Add unreferenced object file in same build dir to ensure cleanup keeps .so
                    (so.parent / "temp.o").write_bytes(b"obj")
                verify.save(run_dir / "summary.json",
                            dict(suite=name, target="android-29", checks=len(android_ndk.EXPECTED),
                                 passed=len(android_ndk.EXPECTED), failed=0,
                                 details=android_ndk.EXPECTED, artifacts=artifacts))
                row = dict(name=name, revision="r", batch_id="b1", status="pass",
                           commands=[dict(step="run", log=f"{name}/run.log", exit_code=0,
                                          sha256=verify.digest(folder / "run.log"))],
                           metrics=verify.suite_metrics(name, folder))
                verify.save(folder / "audit.json", row)
                ndk_rows.append(row)

            # 5. wasm-2d 4 required static libraries + CMakeCache.txt + ctest.xml
            w2d = out / "wasm-2d"
            w2d.mkdir()
            cmds = []
            for step in verify.ROOT_STEPS:
                p = w2d / f"{step}.log"
                p.write_text("ok\n", encoding="utf-8")
                cmds.append(dict(step=step, log=f"wasm-2d/{step}.log", exit_code=0, sha256=verify.digest(p)))
            keys = ["HEADLESS", "RENDERING", *(o + "_TESTS" for o in verify.TEST_OPTIONS)]
            (w2d / "CMakeCache.txt").write_text("BUILD_TESTING:BOOL=ON\n" + "".join(
                f"NOVA_BUILD_{k}:BOOL=ON\n" for k in keys), encoding="utf-8")
            for lib in (*verify.REQUIRED_LIBS, "linked.wasm"):
                (w2d / lib).write_bytes(b"archive")
            (w2d / "CMakeFiles").mkdir()
            (w2d / "CMakeFiles/scratch.o").write_bytes(b"obj")
            xml = ET.Element("testsuite")
            for case in runpy.run_path(str(verify.ROOT / "ci/check_ctest.py"))["expected_tests"]():
                ET.SubElement(xml, "testcase", name=case, status="run")
            ET.ElementTree(xml).write(w2d / "ctest.xml")
            w2d_metrics = verify.build_inventory(w2d, "wasm-2d")
            w2d_metrics["ctest"] = verify.ctest_metrics(verify.ROOT, w2d, "wasm-2d")
            w2d_row = dict(name="wasm-2d", revision="r", batch_id="b1", status="pass",
                           commands=cmds, metrics=w2d_metrics)
            verify.save(w2d / "audit.json", w2d_row)

            for row in (rhi_row, fuzz_row, *ndk_rows, w2d_row):
                self.assertTrue(verify.verify_evidence(out / row["name"], row, evidence_files), row["name"])

            expected_protected = [
                "rhi/artifacts/diff_report.json",
                "fuzz04/wasm/recovery.log",
                "rhi_gles3/run/android-arm64-v8a/libnova_rhi_gles3_android_probe.so",
                "rhi_gles3/run/android-armeabi-v7a/libnova_rhi_gles3_android_probe.so",
                "vulkan_android/run/android-arm64-v8a/libnova_vulkan_android_probe.so",
                "vulkan_android/run/android-armeabi-v7a/libnova_vulkan_android_probe.so",
                *(f"wasm-2d/{lib}" for lib in verify.REQUIRED_LIBS),
            ]
            protected = verify.protected_archive_paths(out, {"evidence_files": evidence_files})
            for rel in expected_protected:
                self.assertIn(rel, evidence_files)
                self.assertIn(rel, protected)

            # Deleting any one of the 5 P1-02 artifact classes must immediately fail verify_evidence.
            for rel in expected_protected:
                with self.subTest(deleted=rel):
                    path = out / rel
                    raw = path.read_bytes()
                    path.unlink()
                    owner = rel.split("/", 1)[0]
                    owner_row = next(r for r in (rhi_row, fuzz_row, *ndk_rows, w2d_row) if r["name"] == owner)
                    self.assertFalse(verify.verify_evidence(out / owner, owner_row))
                    path.write_bytes(raw)

    def test_prune_refuses_missing_mutated_or_escaped_evidence(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "batch"
            report = self.make_archive(out)
            scratch = out / "cache/keep_if_aborted.tmp"
            scratch.parent.mkdir(parents=True)
            scratch.write_bytes(b"scratch")

            # Missing referenced file -> refuse cleanup and leave scratch untouched.
            target = out / "wasm-2d/libnova_rhi.a"
            raw = target.read_bytes()
            target.unlink()
            with self.assertRaisesRegex(ValueError, "missing or redirected protected artifact"):
                verify.prune_unreferenced_artifacts(out, report)
            self.assertTrue(scratch.is_file())
            target.write_bytes(raw)

            # Mutated referenced file -> refuse cleanup.
            target.write_bytes(b"tampered")
            with self.assertRaisesRegex(ValueError, "digest mismatch before cleanup"):
                verify.prune_unreferenced_artifacts(out, report)
            self.assertTrue(scratch.is_file())
            target.write_bytes(raw)

            # Path traversal in evidence_files -> rejected.
            bad_report = copy.deepcopy(report)
            bad_report["evidence_files"]["../outside.txt"] = "a" * 64
            with self.assertRaisesRegex(ValueError, "invalid evidence path"):
                verify.protected_archive_paths(out, bad_report)

    def test_prune_revalidates_the_complete_manifest_before_deletion(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "batch"
            report = self.make_archive(out)
            scratch = out / "scratch.tmp"
            scratch.write_bytes(b"scratch")
            omitted = "wasm-2d/libnova_rhi.a"
            del report["evidence_files"][omitted]
            for rewrite_archive in (False, True):
                with self.subTest(rewrite_archive=rewrite_archive):
                    if rewrite_archive:
                        verify.save(out / "budget_audit.json", report)
                    with self.assertRaisesRegex(ValueError, "manifest differs|unlisted"):
                        verify.prune_unreferenced_artifacts(out, report)
                    self.assertTrue((out / omitted).is_file())
                    self.assertTrue(scratch.is_file())

    def test_prune_refuses_redirected_directory_before_deletion(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            out = base / "batch"
            report = self.make_archive(out)
            cache = out / "scratch"
            cache.mkdir()
            inside = cache / "temp.log"
            inside.write_bytes(b"scratch")
            resolve = Path.resolve

            # Model a Windows junction without requiring link creation privileges.
            def redirected(path, *args, **kwargs):
                return base if path == cache else resolve(path, *args, **kwargs)

            with mock.patch.object(Path, "resolve", redirected):
                with self.assertRaisesRegex(ValueError, "redirected scratch directory"):
                    verify.prune_unreferenced_artifacts(out, report)
            self.assertTrue(inside.is_file())

    def test_main_self_contained_prune_and_release_fail_closed(self):
        with tempfile.TemporaryDirectory() as tmp:
            base = Path(tmp).resolve()
            active = verify.resolve_active_suites(verify.ROOT, tier="pr")
            frozen = {p: "a" * 64 for p in verify.SUITES.values()}
            frozen["docs/roadmap.md"] = "b" * 64
            for folders in verify.EVIDENCE.values():
                frozen.update({f"{p}/evidence.md": "c" * 64 for p in folders.split()})
            revision = verify.sha256(json.dumps(frozen, sort_keys=True).encode()).hexdigest()

            def fake_freeze(out, em, ninja):
                src = out / "s/ge"
                src.mkdir(parents=True, exist_ok=True)
                (src / "README.md").write_text("frozen scratch\n", encoding="utf-8")
                verify.save(out / "inputs.json", dict(source=frozen, relocated=frozen, paths={}, revision=revision))
                return src, frozen, revision

            logs = dict(docs="OK 1 documents", shader_runtime="ALL PASS:", entity_handle_compat="RESULT: PASS",
                        web_host="PASS WEB_HOST runtime-2d backend=WebGL2 lifecycle=ok input=ok shutdown=ok ime=ok")

            def fake_execute(name, src, out, rev, batch_id, env, em, suites=None):
                folder = out / name
                folder.mkdir(parents=True, exist_ok=True)
                (out / "cache" / name).mkdir(parents=True, exist_ok=True)
                (out / "cache" / name / "scratch.tmp").write_bytes(b"cache")
                commands = []
                for step in verify.ROOT_STEPS if name in verify.PROFILES else ("run",):
                    path = folder / (step + ".log")
                    path.write_text(logs.get(name, "Ran 1 test in 0.1s\n\nOK\n"), encoding="utf-8")
                    commands.append(dict(step=step, log=path.relative_to(out).as_posix(),
                                         exit_code=0, sha256=verify.digest(path)))
                if name in verify.PROFILES:
                    keys = ["HEADLESS", "RENDERING", *(o + "_TESTS" for o in verify.TEST_OPTIONS)]
                    (folder / "CMakeCache.txt").write_text("BUILD_TESTING:BOOL=ON\n" + "".join(
                        f"NOVA_BUILD_{k}:BOOL=ON\n" for k in keys), encoding="utf-8")
                    for file in (*verify.REQUIRED_LIBS, "linked.wasm"):
                        (folder / file).write_bytes(b"fixture")
                    (folder / "CMakeFiles").mkdir()
                    (folder / "CMakeFiles/tmp.o").write_bytes(b"obj")
                    xml = ET.Element("testsuite")
                    for case in runpy.run_path(str(verify.ROOT / "ci/check_ctest.py"))["expected_tests"]():
                        ET.SubElement(xml, "testcase", name=case, status="run")
                    ET.ElementTree(xml).write(folder / "ctest.xml")
                    metrics = verify.build_inventory(folder, name)
                    metrics["ctest"] = verify.ctest_metrics(verify.ROOT, folder, name)
                else:
                    if name in active:
                        self.suite_data(folder / "run", name)
                    metrics = verify.suite_metrics(name, folder)
                row = dict(name=name, revision=rev, batch_id=batch_id, status="pass",
                           metrics=metrics, commands=commands)
                verify.save(folder / "audit.json", row)
                return row

            orig_ledger = verify.ledger
            for gate_mode, expected_rc in (("engineering", 0), ("release", 2)):
                out = base / f"run_{gate_mode}"
                buf = io.StringIO()
                with mock.patch.object(verify, "environment", return_value=(dict(EM_CONFIG="cfg"), base / "em", base / "ninja")), \
                     mock.patch.object(verify, "freeze", side_effect=fake_freeze), \
                     mock.patch.object(verify, "inventory", return_value=frozen), \
                     mock.patch.object(verify, "resolve_active_suites", return_value=dict(active)), \
                     mock.patch.object(verify, "execute", side_effect=fake_execute), \
                     mock.patch.object(verify, "ledger", side_effect=lambda s, r, f, a, tier="all": orig_ledger(verify.ROOT, r, f, a, tier=tier, inventory_only=True)), \
                     contextlib.redirect_stdout(buf), \
                     mock.patch.object(sys, "argv", ["verify.py", "--output", str(out), "--tier", "pr",
                                                     "--gate-mode", gate_mode, "--prune-unreferenced"]):
                    rc = verify.main()
                self.assertEqual(rc, expected_rc, buf.getvalue())
                report = verify.read(out / "budget_audit.json")
                self.assertEqual(report["engineering_regression_gate"], "pass")
                self.assertEqual(report["product_release_gate"], "blocked")
                self.assertTrue(report["archive_readback"]["ok"])
                self.assertGreater(report["archive_pruned"]["removed_files"], 0)
                self.assertFalse((out / "cache").exists())
                self.assertFalse((out / "s").exists())
                self.assertIn("Post-run archive readback: `PASS`", (out / "budget_audit.md").read_text(encoding="utf-8"))
                # Standalone CLI --verify-archive must also exit 0 on the self-contained pruned archive.
                verify_buf = io.StringIO()
                with contextlib.redirect_stdout(verify_buf), \
                     mock.patch.object(sys, "argv", ["verify.py", "--verify-archive", str(out)]):
                    self.assertEqual(verify.main(), 0, verify_buf.getvalue())
                self.assertIn("Archive readback PASS", verify_buf.getvalue())

            # --verify-archive cannot be combined with --prune-unreferenced.
            with contextlib.redirect_stderr(io.StringIO()), \
                 mock.patch.object(sys, "argv", ["verify.py", "--verify-archive", str(base / "run_engineering"), "--prune-unreferenced"]):
                with self.assertRaises(SystemExit):
                    verify.main()

            # If self-readback fails after write, main() must fail closed (exit 1).
            out_fail = base / "run_readback_fail"
            with mock.patch.object(verify, "environment", return_value=(dict(EM_CONFIG="cfg"), base / "em", base / "ninja")), \
                 mock.patch.object(verify, "freeze", side_effect=fake_freeze), \
                 mock.patch.object(verify, "inventory", return_value=frozen), \
                 mock.patch.object(verify, "resolve_active_suites", return_value=dict(active)), \
                 mock.patch.object(verify, "execute", side_effect=fake_execute), \
                 mock.patch.object(verify, "ledger", side_effect=lambda s, r, f, a, tier="all": orig_ledger(verify.ROOT, r, f, a, tier=tier, inventory_only=True)), \
                 mock.patch.object(verify, "verify_archive_readback", side_effect=ValueError("simulated missing artifact")), \
                 contextlib.redirect_stdout(io.StringIO()), \
                 mock.patch.object(sys, "argv", ["verify.py", "--output", str(out_fail), "--tier", "pr", "--gate-mode", "engineering"]):
                self.assertEqual(verify.main(), 1)
            failed_report = verify.read(out_fail / "budget_audit.json")
            self.assertEqual(failed_report["engineering_regression_gate"], "fail")
            self.assertFalse(failed_report["archive_readback"]["ok"])


if __name__ == "__main__":
    unittest.main()
