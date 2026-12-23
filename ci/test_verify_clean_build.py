"""Unit tests for ci/verify_clean_build.py (ADR-0021 WASM-only clean build + Chrome WebGL2 / Android NDK)."""
from __future__ import annotations

import copy
import json
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

CI_DIR = Path(__file__).resolve().parent
if str(CI_DIR) not in sys.path:
    sys.path.insert(0, str(CI_DIR))

import verify_clean_build as vcb  # noqa: E402


_CASES = runpy.run_path(str(CI_DIR / "runtime2d_cases.py"))


def _child_programs() -> list[dict]:
    return [
        {"name": name, "exit": 0, "summary": marker,
         "jsSha256": f"{2 * i + 1:064x}", "wasmSha256": f"{2 * i + 2:064x}"}
        for i, (name, marker) in enumerate(_CASES["CASES"].items())
    ]


def _valid_runtime2d_log(report: dict) -> str:
    rows = report["wasmTests"]["childPrograms"]
    evidence = "".join(_CASES["log_line"](row) + "\n" for row in rows)
    suites = ["RUNTIME2D_PROFILE dascript=ON ui=ON"]
    for name in report["wasmTests"]["inProcessCases"]:
        if name == "TestP002TransactionalScriptAndLevels":
            suites.append("RUNTIME2D_ROLLBACK panic=boom_p0_02_audit level=1 score=15 recoveredScore=20")
        suites.append(_CASES["SUITE_PREFIX"] + name)
    return "\n".join(suites) + "\n" + evidence + "ALL CHECKS PASSED. Report written\n"


def _valid_runtime2d_report() -> dict:
    core_modules = {
        "uiSystem": True,
        "uiWindowStack": True,
        "rhiDevice": True,
        "renderGraph": True,
        "renderer2D": True,
        "shaderLibrary": True,
        "assetManager": True,
        "palAsyncReadQueue": True,
        "vfxSystem": True,
    }
    return {
        "target": "engine/runtime_2d",
        "platformMatrix": "wasm32-emscripten+webgl2",
        "staticAudits": {"checkedFiles": 24, "examplesRefs": 0, "saveRefs": 0, "stlViolations": 0,
                         "win32Refs": 0, "animRefs": 0},
        "shaders": "PASS",
        "headerIsolation": {"status": "PASS", "compiler": "em++", "leakedHeaders": 0},
        "wasmTests": {"status": "PASS", "suites": len(_CASES["REQUIRED_SUITES"]),
                      "inProcessCases": list(_CASES["REQUIRED_SUITES"]), "childPrograms": _child_programs(),
                      "mapAudit": {"map": "nova_runtime_2d_tests.map", "animRefs": 0, "saveRefs": 0},
                      "outputTail": ["PASS: engine/runtime_2d test suite (0 failures)"]},
        "shippingIsolation": {
            "status": "PASS",
            "nmTool": "llvm-nm.exe",
            "scannedArchives": ["libnova_runtime_2d.a", "libnova_diagnostics.a"],
            "aiProbeSymbols": 0,
            "debugDrawSymbols": 0,
            "scopedCpuZoneSymbols": 0,
            "mapForbiddenRefs": 0,
            "mapAudit": {"map": "nova_runtime_2d_shipping_probe.map", "animRefs": 0, "saveRefs": 0},
            "probeOutput": "PASS: shipping_probe liveResources=0 pendingDeferred=0 leaks=0",
        },
        "activeModules": {
            "development": {
                "buildProfile": "Development",
                "shippingProfile": False,
                "aiProbeCompiled": True,
                "aiProbeActive": True,
                "debugDrawCompiled": True,
                "scopedCpuZoneCompiled": True,
                **core_modules,
            },
            "shipping": {
                "buildProfile": "Shipping",
                "shippingProfile": True,
                "aiProbeCompiled": False,
                "aiProbeActive": False,
                "debugDrawCompiled": False,
                "scopedCpuZoneCompiled": False,
                **core_modules,
                "liveResources": 0,
                "pendingDeferred": 0,
            },
        },
        "wasmWebGL2Gpu": {"status": "PASS", "report": "PASS|webgl2",
                          "mapAudit": {"map": "nova_runtime_2d_webgl2_verify.map", "animRefs": 0, "saveRefs": 0}},
        "repoChecks": {"scriptsUnittest": "PASS", "scriptsTail": "OK"},
    }


class VerifyCleanBuildTests(unittest.TestCase):
    def test_junit_cannot_replace_missing_target_with_duplicate_or_empty_run(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            xml = Path(tmp) / "junit.xml"
            names = list(runpy.run_path(str(CI_DIR / "check_ctest.py"))["expected_tests"]())
            for case_names, count, ok in ((names, 30, True), ([], 0, False),
                                          (names[:-1] + [names[0]], 30, False)):
                cases = "".join(f'<testcase name="{name}" status="run"/>' for name in case_names)
                xml.write_text(f'<testsuite tests="{count}" failures="0" skipped="0" errors="0">{cases}</testsuite>',
                               encoding="utf-8")
                self.assertEqual(vcb.parse_junit(xml, count)["ok"], ok)

    def test_batch_rejects_foreign_and_modified_evidence(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp).resolve()
            xml = out / "junit/wasm-2d.xml"
            xml.parent.mkdir()
            xml.write_bytes(b"this batch")
            junit = {"wasm-2d": {"junit_path": str(xml), "junit_sha256": vcb.sha256_file(xml)}}
            runtime = {"enabled": False}
            self.assertFalse(vcb.check_batch_files(out, [], junit, runtime))
            self.assertTrue(vcb.check_batch_files(out, [], {}, runtime))
            self.assertTrue(vcb.check_batch_files(out, [], dict(junit, native={}), runtime))
            self.assertTrue(vcb.check_batch_files(out, [], junit, {"enabled": True}))
            xml.write_bytes(b"previous batch")
            self.assertTrue(vcb.check_batch_files(out, [], junit, runtime))
            xml.write_bytes(b"this batch")
            foreign = out / "previous.xml"
            foreign.write_bytes(xml.read_bytes())
            junit["wasm-2d"]["junit_path"] = str(foreign)
            self.assertTrue(vcb.check_batch_files(out, [], junit, runtime))

    def test_expected_ctest_profiles_converged_to_wasm_only(self) -> None:
        self.assertEqual(vcb.EXPECTED_CTEST_COUNTS, {"wasm-2d": 30})
        self.assertNotIn("native-2d", vcb.EXPECTED_CTEST_COUNTS)
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            with self.assertRaisesRegex(ValueError, "ADR-0021"):
                vcb.run_profile(
                    profile="native-2d",
                    clean_src=root,
                    build_dir=root / "b",
                    junit_path=root / "j.xml",
                    log_dir=root / "logs",
                    env=dict(os.environ),
                    em_dir=root,
                    jobs=1,
                    em_cache_dir=None,
                )

    def test_build_runtime2d_command_flags(self) -> None:
        src = Path("C:/work/src")
        out = Path("C:/work/out/rt2d")
        cmd_full = vcb.build_runtime2d_command(src, out)
        self.assertEqual(cmd_full[-3:], [str(src / "engine/runtime_2d/verify.py"), "--out", str(out)])
        self.assertNotIn("--skip-chrome", cmd_full)

        cmd_skip = vcb.build_runtime2d_command(src, out, skip_chrome=True)
        self.assertIn("--skip-chrome", cmd_skip)

    def test_runtime2d_in_process_suites_require_real_execution(self) -> None:
        good = _valid_runtime2d_report()
        log = _valid_runtime2d_log(good)
        self.assertTrue(vcb.validate_runtime2d_report(good, log)[0])
        first = _CASES["SUITE_PREFIX"] + good["wasmTests"]["inProcessCases"][0] + "\n"
        for invalid in (log.replace(first, ""), log + first, log.replace(first, first.upper())):
            self.assertFalse(vcb.validate_runtime2d_report(good, invalid)[0])
        for change in (lambda names: names.reverse(), lambda names: names.pop(),
                       lambda names: names.append(names[0]), lambda names: names.append(""),
                       lambda names: names.__setitem__(-1, "TestUnknown")):
            report = copy.deepcopy(good)
            wasm = report["wasmTests"]
            change(wasm["inProcessCases"])
            wasm["suites"] = len(wasm["inProcessCases"])
            self.assertFalse(vcb.validate_runtime2d_report(report, _valid_runtime2d_log(report))[0])
        # The pre-HUD runner still clears the historical minimum. Removing
        # the case from both the report and its log must be rejected.
        stale = copy.deepcopy(good)
        entries = stale["wasmTests"]["inProcessCases"]
        self.assertIn("TestC11SafeHudReflow", entries)
        entries.remove("TestC11SafeHudReflow")
        stale["wasmTests"]["suites"] = len(entries)
        self.assertFalse(vcb.validate_runtime2d_report(stale, _valid_runtime2d_log(stale))[0])
        for invalid in (None, 36, [], [{}], ["\nPASS"]):
            report = copy.deepcopy(good)
            report["wasmTests"]["inProcessCases"] = invalid
            self.assertFalse(vcb.validate_runtime2d_report(report, log)[0])
        for wrong_count in (28, 32, True, len(_CASES["REQUIRED_SUITES"]) + 1):
            report = copy.deepcopy(good)
            report["wasmTests"]["suites"] = wrong_count
            self.assertFalse(vcb.validate_runtime2d_report(report, log)[0])

    def test_runtime2d_requires_real_script_rollback_and_full_profile(self) -> None:
        report = _valid_runtime2d_report()
        log = _valid_runtime2d_log(report)
        profile = _CASES["REQUIRED_PROFILE"] + "\n"
        rollback = _CASES["REQUIRED_ROLLBACK"] + "\n"
        names = report["wasmTests"]["inProcessCases"]
        self.assertEqual(_CASES["suite_names"](log), names)
        self.assertEqual(_CASES["check_suites"](names, len(names), log), [])
        for invalid in (
            log.replace(profile, ""), log + profile, log.replace("dascript=ON", "dascript=OFF"),
            log.replace("ui=ON", "ui=OFF"), log.replace(rollback, ""), log + rollback,
            log.replace(rollback, "") + rollback, log.replace("recoveredScore=20", "recoveredScore=15"),
            log + "RUNTIME2D_SKIP TestPausedScriptUi requires=dascript,ui\n",
            log + "RUNTIME2D_FAIL TestExternalPngLoadingAndFallback failures=1\n",
        ):
            with self.subTest(change=next((line for line in invalid.splitlines() if line not in log), "missing/duplicate")):
                self.assertEqual(_CASES["suite_names"](invalid), names)
                self.assertFalse(vcb.validate_runtime2d_report(report, invalid)[0])

    def test_runtime2d_child_programs_require_matching_logs_and_artifacts(self) -> None:
        good = _valid_runtime2d_report()
        rows = good["wasmTests"]["childPrograms"]
        log = _valid_runtime2d_log(good)
        self.assertEqual(11, len(rows))
        self.assertIn("nova_offscreen_retire_tests", {r["name"] for r in rows})
        for invalid_log in ("ALL CHECKS PASSED.\n", log + log, log.split("\n", 1)[1],
                            log.replace(rows[0]["jsSha256"], "c" * 64)):
            self.assertFalse(vcb.validate_runtime2d_report(good, invalid_log)[0])
        for change in (
            lambda r: r.pop(),
            lambda r: r.reverse(),
            lambda r: r.append(r[0]),
            lambda r: r[0].update(exit=False),
            lambda r: r[0].update(exit=1),
            lambda r: r[0].update(name=r[1]["name"]),
            lambda r: r[0].update(summary="PASS"),
            lambda r: r[0].update(summary="FAIL"),
            lambda r: r[0].update(jsSha256="bad"),
            lambda r: r[0].update(wasmSha256=r[1]["wasmSha256"]),
            lambda r: r[0].pop("wasmSha256"),
        ):
            bad = copy.deepcopy(good)
            change(bad["wasmTests"]["childPrograms"])
            # An internally matching log and report cannot excuse a bad result.
            self.assertFalse(vcb.validate_runtime2d_report(bad, _valid_runtime2d_log(bad))[0])

    def test_runtime2d_runner_rejects_false_success_or_changed_binary(self) -> None:
        first, marker = next(iter(_CASES["CASES"].items()))
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "bin").mkdir()
            js = root / "bin" / (first + ".js")
            wasm = js.with_suffix(".wasm")
            js.write_bytes(b"mock script")
            wasm.write_bytes(b"\0asm\x01\0\0\0")
            for stdout, stderr in ((marker + "\n" + marker, ""), ("", marker),
                                   ("FAIL case\n" + marker, ""), (marker, "FAILED check"),
                                   (marker + "\nunfinished", "")):
                completed = subprocess.CompletedProcess([], 0, stdout, stderr)
                with self.assertRaisesRegex(ValueError, "invalid execution evidence"):
                    _CASES["run_cases"](root, "node", {}, mock.Mock(return_value=completed))

            def replace_after_run(*args, **kwargs):
                wasm.write_bytes(b"\0asm\x01\0\0\0changed")
                return subprocess.CompletedProcess([], 0, marker, "")

            with self.assertRaisesRegex(ValueError, "changed during execution"):
                _CASES["run_cases"](root, "node", {}, replace_after_run)

    def test_validate_runtime2d_report_enforces_wasm_and_webgl2_gates(self) -> None:
        good = _valid_runtime2d_report()
        log_ok = _valid_runtime2d_log(good)
        ok, errs = vcb.validate_runtime2d_report(good, log_ok)
        self.assertTrue(ok, errs)
        self.assertEqual(errs, [])

        # Missing log marker fails closed.
        ok_nolog, errs_nolog = vcb.validate_runtime2d_report(good, "done\n")
        self.assertFalse(ok_nolog)
        self.assertTrue(any("ALL CHECKS PASSED." in e for e in errs_nolog))

        # Mutations must fail closed.
        mutations = [
            ("retired_platform", lambda d: d.update(platformMatrix="windows-x64-mingw")),
            ("mixed_target", lambda d: d.update(nativeTests={"status": "PASS"})),
            ("empty_audit", lambda d: d["staticAudits"].update(checkedFiles=0)),
            ("animation", lambda d: d["staticAudits"].update(animRefs=1)),
            ("win32", lambda d: d["staticAudits"].update(win32Refs=1)),
            ("empty_suites", lambda d: d["wasmTests"].update(suites=0)),
            ("old_suites_11", lambda d: d["wasmTests"].update(suites=11)),
            ("missing_link_map", lambda d: d["wasmTests"].pop("mapAudit")),
            ("missing_execution", lambda d: d["wasmTests"].update(outputTail=[])),
            ("missing_children", lambda d: d["wasmTests"].pop("childPrograms")),
            ("missing_shipping_isolation", lambda d: d.pop("shippingIsolation")),
            ("shipping_status_fail", lambda d: d["shippingIsolation"].update(status="FAIL")),
            ("shipping_bad_nm_tool", lambda d: d["shippingIsolation"].update(nmTool="objdump")),
            ("shipping_missing_archive", lambda d: d["shippingIsolation"].update(scannedArchives=["libnova_runtime_2d.a"])),
            ("shipping_ai_probe_sym", lambda d: d["shippingIsolation"].update(aiProbeSymbols=1)),
            ("shipping_ai_probe_bool", lambda d: d["shippingIsolation"].update(aiProbeSymbols=False)),
            ("shipping_debug_draw_sym", lambda d: d["shippingIsolation"].update(debugDrawSymbols=1)),
            ("shipping_cpu_zone_sym", lambda d: d["shippingIsolation"].update(scopedCpuZoneSymbols=1)),
            ("shipping_map_forbidden", lambda d: d["shippingIsolation"].update(mapForbiddenRefs=1)),
            ("shipping_map_audit", lambda d: d["shippingIsolation"].pop("mapAudit")),
            ("shipping_probe_leak", lambda d: d["shippingIsolation"].update(
                probeOutput="PASS: shipping_probe liveResources=0 pendingDeferred=0 leaks=1")),
            ("missing_active_modules", lambda d: d.pop("activeModules")),
            ("missing_active_shipping", lambda d: d["activeModules"].pop("shipping")),
            ("dev_ai_probe_inactive", lambda d: d["activeModules"]["development"].update(aiProbeActive=False)),
            ("dev_missing_core_mod", lambda d: d["activeModules"]["development"].pop("vfxSystem")),
            ("ship_ai_probe_compiled", lambda d: d["activeModules"]["shipping"].update(aiProbeCompiled=True)),
            ("ship_debug_draw_compiled", lambda d: d["activeModules"]["shipping"].update(debugDrawCompiled=True)),
            ("ship_cpu_zone_compiled", lambda d: d["activeModules"]["shipping"].update(scopedCpuZoneCompiled=True)),
            ("ship_live_resources", lambda d: d["activeModules"]["shipping"].update(liveResources=1)),
            ("ship_live_resources_bool", lambda d: d["activeModules"]["shipping"].update(liveResources=False)),
            ("ship_pending_deferred", lambda d: d["activeModules"]["shipping"].update(pendingDeferred=1)),
            ("ship_missing_field", lambda d: d["activeModules"]["shipping"].pop("pendingDeferred")),
            ("empty_gpu_report", lambda d: d["wasmWebGL2Gpu"].update(report="")),
            ("missing_repo_checks", lambda d: d.pop("repoChecks")),
            ("stl_violation", lambda d: d["staticAudits"].update(stlViolations=1)),
            ("examples_ref", lambda d: d["staticAudits"].update(examplesRefs=1)),
            ("save_ref", lambda d: d["staticAudits"].update(saveRefs=1)),
            ("shader_fail", lambda d: d.update(shaders="FAIL")),
            ("header_leak", lambda d: d["headerIsolation"].update(leakedHeaders=2)),
            ("wasm_fail", lambda d: d["wasmTests"].update(status="FAIL")),
            ("gl_fail", lambda d: d["wasmWebGL2Gpu"].update(status="SKIPPED")),
        ]
        for label, mutate in mutations:
            with self.subTest(mutation=label):
                bad = copy.deepcopy(good)
                mutate(bad)
                ok_bad, _ = vcb.validate_runtime2d_report(bad, log_ok)
                self.assertFalse(ok_bad)

        # Explicit skip_chrome allows SKIPPED WebGL2 GPU status while still enforcing wasm/static gates.
        skipped_gpu = copy.deepcopy(good)
        skipped_gpu["wasmWebGL2Gpu"] = {"status": "SKIPPED"}
        ok_skip, errs_skip = vcb.validate_runtime2d_report(
            skipped_gpu, log_ok, skip_chrome=True
        )
        self.assertTrue(ok_skip, errs_skip)

    def test_validate_runtime2d_report_rfc0012_shipping_and_suite_growth(self) -> None:
        expanded = _valid_runtime2d_report()
        expanded["wasmTests"]["inProcessCases"].append("TestFutureExtension")
        expanded["wasmTests"]["suites"] += 1
        log_ok = _valid_runtime2d_log(expanded)
        expanded["shippingIsolation"]["scannedArchives"] = [
            "libnova_runtime_2d.a",
            "libnova_diagnostics.a",
            "libnova_ui.a",
            "libnova_rhi.a",
        ]
        expanded["shippingIsolation"]["desktopGlyphRasterizerSymbols"] = 0
        expanded["shippingIsolation"]["nullDeviceSymbols"] = 0
        expanded["shippingIsolation"]["forTestSymbols"] = 0
        ok, errs = vcb.validate_runtime2d_report(expanded, log_ok)
        self.assertTrue(ok, errs)

        bad_mutations = [
            ("suites_below_floor_27", lambda d: d["wasmTests"].update(suites=27)),
            ("suites_bool", lambda d: d["wasmTests"].update(suites=True)),
            ("desktop_glyph_leak", lambda d: d["shippingIsolation"].update(desktopGlyphRasterizerSymbols=1)),
            ("desktop_glyph_bool", lambda d: d["shippingIsolation"].update(desktopGlyphRasterizerSymbols=False)),
            ("null_device_leak", lambda d: d["shippingIsolation"].update(nullDeviceSymbols=2)),
            ("for_test_leak", lambda d: d["shippingIsolation"].update(forTestSymbols=1)),
            ("unknown_shipping_key", lambda d: d["shippingIsolation"].update(unexpectedField=0)),
            ("duplicate_archive", lambda d: d["shippingIsolation"].update(
                scannedArchives=["libnova_runtime_2d.a", "libnova_diagnostics.a", "libnova_ui.a", "libnova_ui.a"]
            )),
            ("non_archive_entry", lambda d: d["shippingIsolation"].update(
                scannedArchives=["libnova_runtime_2d.a", "libnova_diagnostics.a", "not_an_archive.txt"]
            )),
        ]
        for label, mutate in bad_mutations:
            with self.subTest(mutation=label):
                bad = copy.deepcopy(expanded)
                mutate(bad)
                ok_bad, _ = vcb.validate_runtime2d_report(bad, log_ok)
                self.assertFalse(ok_bad)

    def test_explicit_seed_overrides_installed_cache_and_is_not_mutated(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bundled = root / "sdk/cache"
            pinned = root / "pinned"
            for directory in (bundled, pinned):
                directory.mkdir(parents=True)
                (directory / "version").write_text(directory.name, encoding="utf-8")
            for name in ("python-em-cache", "em-cache"):
                dest = root / name
                vcb.seed_isolated_em_cache(bundled.parent, dest, explicit_seed=str(pinned))
                self.assertEqual((dest / "version").read_text(encoding="utf-8"), "pinned")
                (dest / "version").write_text("modified", encoding="utf-8")
            self.assertEqual((pinned / "version").read_text(encoding="utf-8"), "pinned")
            self.assertEqual((bundled / "version").read_text(encoding="utf-8"), "cache")
            with self.assertRaisesRegex(RuntimeError, "NOVA_EM_CACHE_SEED"):
                vcb.seed_isolated_em_cache(bundled.parent, root / "bad", explicit_seed=str(root / "missing"))

    def test_seed_isolated_em_cache_fallback_preserves_isolation(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            em_dir = root / "dotnet_em"
            em_dir.mkdir()
            fallback_seed = root / "dotnet_cache"
            fallback_seed.mkdir()
            (fallback_seed / "sysroot_install.stamp").write_text("ok\n", encoding="utf-8")
            (fallback_seed / "cache.lock").write_text("lock\n", encoding="utf-8")

            isolated = root / "isolated_cache"
            used = vcb.seed_isolated_em_cache(em_dir, isolated, fallback_seed=fallback_seed)
            self.assertEqual(used, fallback_seed)
            self.assertTrue((isolated / "sysroot_install.stamp").is_file())
            self.assertFalse((isolated / "cache.lock").exists())

    def test_run_runtime2d_integration_seeds_em_cache_and_fails_closed(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            clean_src = root / "src"
            script = clean_src / "engine/runtime_2d/verify.py"
            script.parent.mkdir(parents=True)
            em_dir = root / "em"
            (em_dir / "cache").mkdir(parents=True)
            (em_dir / "cache/sysroot.stamp").write_text("seeded\n", encoding="utf-8")
            (em_dir / "cache/cache.lock").write_text("ignore\n", encoding="utf-8")

            good_report = _valid_runtime2d_report()
            script.write_text(
                "import argparse, json\n"
                "from pathlib import Path\n"
                "p = argparse.ArgumentParser()\n"
                "p.add_argument('--out', type=Path, required=True)\n"
                "a = p.parse_args()\n"
                "a.out.mkdir(parents=True, exist_ok=True)\n"
                f"(a.out / 'verify_report.json').write_text({json.dumps(json.dumps(good_report))}, encoding='utf-8')\n"
                f"print({_valid_runtime2d_log(good_report)!r})\n",
                encoding="utf-8",
            )
            rt2d_out = root / "rt2d_ok"
            # This fixture exercises the bundled SDK cache regardless of the
            # machine's explicitly selected archive for real WASM builds.
            test_env = dict(os.environ, PYTHONDONTWRITEBYTECODE="1", NOVA_EM_CACHE_SEED="")
            step, summary = vcb.run_runtime2d_integration(
                clean_src=clean_src,
                rt2d_out=rt2d_out,
                log_dir=root / "logs",
                env=test_env,
                em_dir=em_dir,
            )
            self.assertEqual(step["status"], "pass")
            self.assertEqual(summary["status"], "pass")
            self.assertTrue((rt2d_out / "em_cache/sysroot.stamp").is_file())
            self.assertFalse((rt2d_out / "em_cache/cache.lock").exists())

            # Zero exit with failed report must fail closed.
            bad_report = copy.deepcopy(good_report)
            bad_report["wasmTests"]["status"] = "FAIL"
            script.write_text(
                "import argparse, json\n"
                "from pathlib import Path\n"
                "p = argparse.ArgumentParser()\n"
                "p.add_argument('--out', type=Path, required=True)\n"
                "a = p.parse_args()\n"
                "a.out.mkdir(parents=True, exist_ok=True)\n"
                f"(a.out / 'verify_report.json').write_text({json.dumps(json.dumps(bad_report))}, encoding='utf-8')\n"
                f"print({_valid_runtime2d_log(good_report)!r})\n",
                encoding="utf-8",
            )
            step_bad, summary_bad = vcb.run_runtime2d_integration(
                clean_src=clean_src,
                rt2d_out=root / "rt2d_bad",
                log_dir=root / "logs_bad",
                env=test_env,
                em_dir=em_dir,
            )
            self.assertEqual(step_bad["status"], "fail")
            self.assertEqual(summary_bad["status"], "fail")
            self.assertTrue(summary_bad["validation_errors"])

            # An exit-zero skip is only valid as a diagnostic, never as full integration.
            good_report["wasmWebGL2Gpu"] = {"status": "SKIPPED"}
            script.write_text(
                "import sys\nfrom pathlib import Path\n"
                f"(Path(sys.argv[2]) / 'verify_report.json').write_text({json.dumps(good_report)!r}, encoding='utf-8')\n"
                f"print({_valid_runtime2d_log(good_report)!r})\n",
                encoding="utf-8",
            )
            for skip, status in ((False, "fail"), (True, "diagnostic")):
                step, summary = vcb.run_runtime2d_integration(
                    clean_src=clean_src, rt2d_out=root / status, log_dir=root / status / "logs",
                    env=dict(os.environ), em_dir=em_dir, skip_chrome=skip,
                )
                self.assertEqual(step["commands"][0]["exit_code"], 0)
                self.assertEqual(step["status"], status)
                self.assertEqual(summary["status"], status)

    def test_optional_flags_require_parent_flags(self) -> None:
        proc = subprocess.run(
            [sys.executable, "-B", str(CI_DIR / "verify_clean_build.py"), "--skip-runtime2d-chrome"],
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(proc.returncode, 0)
        self.assertIn("--with-runtime2d-integration", proc.stderr)

        proc_ndk = subprocess.run(
            [sys.executable, "-B", str(CI_DIR / "verify_clean_build.py"), "--android-ndk", "C:/nonexistent"],
            capture_output=True,
            text=True,
        )
        self.assertNotEqual(proc_ndk.returncode, 0)
        self.assertIn("--with-android-ndk", proc_ndk.stderr)

    def test_android_ndk_toolchain_resolution(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            ndk = Path(tmp) / "ndk"
            tc = ndk / "build/cmake/android.toolchain.cmake"
            tc.parent.mkdir(parents=True)
            tc.write_text("# mock ndk toolchain\n", encoding="utf-8")
            resolved = vcb.resolve_android_ndk_toolchain(ndk, {})
            self.assertEqual(resolved, tc.resolve())
            with self.assertRaises(RuntimeError):
                vcb.resolve_android_ndk_toolchain(Path(tmp) / "missing", {})
            broken = Path(tmp) / "absent"
            with self.assertRaisesRegex(RuntimeError, "--android-ndk.*absent"):
                vcb.resolve_android_ndk_toolchain(broken, {"ANDROID_NDK_HOME": str(ndk)})
            with self.assertRaisesRegex(RuntimeError, "ANDROID_NDK_HOME.*absent"):
                vcb.resolve_android_ndk_toolchain(None, {"ANDROID_NDK_HOME": str(broken),
                                                         "ANDROID_NDK_ROOT": str(ndk)})
            self.assertEqual(vcb.resolve_android_ndk_toolchain(ndk, {"ANDROID_NDK_HOME": str(broken)}), tc)

    def test_explicit_web_sdk_cannot_fall_back_to_a_foreign_path(self):
        with tempfile.TemporaryDirectory() as tmp, mock.patch.dict(os.environ, {}, clear=True):
            root = Path(tmp)
            with self.assertRaisesRegex(RuntimeError, "no Emscripten installation"):
                vcb.resolve_toolchain(root, root)
            (root / "emsdk/install/emscripten").mkdir(parents=True)
            with mock.patch.object(vcb.shutil, "which", side_effect=lambda name, path: str(root / name)):
                with self.assertRaisesRegex(RuntimeError, "requires em"):
                    vcb.resolve_toolchain(root, root)
            os.environ["NOVA_EM_CACHE_SEED"] = str(root / "absent")
            with self.assertRaisesRegex(RuntimeError, "NOVA_EM_CACHE_SEED"):
                vcb.resolve_toolchain(root, root)

    def test_explicit_backend_cli_does_not_run_an_unrelated_profile(self):
        for flags, diagnostic in [
            (["--target", "windows", "--backend", "Vulkan"], "D3D12"),
            (["--target", "android"], "GLES3"),
            (["--backend", "WebGL2"], "--target"),
            (["--target", "android", "--backend", "GLES3", "--vma-include", "unused"], "Vulkan"),
            (["--target", "web", "--with-android-ndk"], "standalone"),
            (["--target", "ios", "--toolchain-root", "unused"], "Web"),
        ]:
            with self.subTest(flags=flags):
                proc = subprocess.run([sys.executable, "-B", str(CI_DIR / "verify_clean_build.py"), *flags],
                                      capture_output=True, text=True)
                self.assertEqual(proc.returncode, 2)
                self.assertIn(diagnostic, proc.stderr)

    def test_backend_build_requires_requested_archive_and_cache(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache = root / "CMakeCache.txt"
            artifact = root / "libnova_rhi_gles3.a"
            cache.write_text("NOVA_TARGET:STRING=android\nNOVA_BACKEND:STRING=Vulkan\n")
            def verify():
                return vcb.check_backend_archive(root, "android", "GLES3", "nova_rhi_gles3")

            with self.assertRaisesRegex(RuntimeError, "Vulkan"):
                verify()
            cache.write_text("NOVA_TARGET:STRING=android\nNOVA_BACKEND:STRING=GLES3\n")
            with self.assertRaisesRegex(RuntimeError, "expected one"):
                verify()
            artifact.write_bytes(b"!<arch>\n")
            with self.assertRaisesRegex(RuntimeError, "invalid or empty"):
                verify()
            artifact.write_bytes(b"!<arch>\n" + b"x" * 60)
            with self.assertRaisesRegex(RuntimeError, "invalid or empty"):
                verify()
            header = b"!<arch>\n" + b"lib.o/".ljust(48) + b"4".ljust(10) + b"`\n"
            artifact.write_bytes(header + b"ab")
            with self.assertRaisesRegex(RuntimeError, "invalid or empty"):
                verify()
            artifact.write_bytes(header + b"abcd")
            self.assertEqual(verify()["sha256"], vcb.sha256_file(artifact))
            (root / "duplicate").mkdir()
            (root / "duplicate" / artifact.name).write_bytes(artifact.read_bytes())
            with self.assertRaisesRegex(RuntimeError, "expected one"):
                verify()

    def test_android_backend_probe_isolated_from_web_and_fails_before_cmake_on_missing_vma(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp).resolve()
            src = root / "src"
            src.mkdir()
            (src / "CMakeLists.txt").write_text("project(test)\n")
            tc = root / "ndk/build/cmake/android.toolchain.cmake"
            tc.parent.mkdir(parents=True)
            tc.write_text("# test\n")
            out = root / "out"
            with mock.patch.object(vcb, "resolve_toolchain", side_effect=AssertionError("Web probe")), \
                    mock.patch.object(vcb, "run_command", side_effect=AssertionError("CMake started")):
                rc = vcb.main(["--source", str(src), "--output", str(out), "--target", "android",
                               "--backend", "Vulkan", "--android-ndk", str(root / "ndk"),
                               "--vma-include", str(root / "bad")])
            self.assertEqual(rc, 1)
            record = json.loads((out / "clean_build_report.json").read_text(encoding="utf-8"))
            self.assertFalse(record["ok"])
            self.assertFalse(record["device_tested"])
            self.assertTrue(record["source_tree"]["post_run_clean"])
            self.assertIn("vk_mem_alloc.h", record["graphics"]["error"])
            self.assertEqual(record["graphics"]["commands"], [])

    def test_local_runtime2d_integration_and_release_gate_modes(self) -> None:
        help_text = subprocess.check_output(
            [sys.executable, "-B", str(CI_DIR / "verify_clean_build.py"), "--help"], text=True,
        )
        self.assertIn("--with-runtime2d-integration", help_text)
        review = runpy.run_path(str(CI_DIR.parent / "tests/final-review/verify.py"))
        self.assertEqual(review["SUITES"]["runtime_2d"], "engine/runtime_2d/verify.py")
        self.assertEqual(set(review["PROFILES"]), set(vcb.EXPECTED_CTEST_COUNTS))
        for mode, expected_exit in (("engineering", 0), ("release", 2)):
            with self.subTest(mode=mode):
                gate = review["evaluate_gates"](True, {}, gate_mode=mode, inventory_only=True)
                self.assertEqual(gate["engineering_regression_gate"], "not_run")
                self.assertEqual(gate["product_release_gate"], "blocked")
                self.assertEqual(gate["exit_code"], expected_exit)


if __name__ == "__main__":
    unittest.main()
