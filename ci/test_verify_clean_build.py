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

CI_DIR = Path(__file__).resolve().parent
if str(CI_DIR) not in sys.path:
    sys.path.insert(0, str(CI_DIR))

import verify_clean_build as vcb  # noqa: E402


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
        "wasmTests": {"status": "PASS", "suites": 28,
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

    def test_validate_runtime2d_report_enforces_wasm_and_webgl2_gates(self) -> None:
        good = _valid_runtime2d_report()
        log_ok = "ALL CHECKS PASSED. Report written\n"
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
                "print('ALL CHECKS PASSED. Report written')\n",
                encoding="utf-8",
            )
            rt2d_out = root / "rt2d_ok"
            step, summary = vcb.run_runtime2d_integration(
                clean_src=clean_src,
                rt2d_out=rt2d_out,
                log_dir=root / "logs",
                env=dict(os.environ, PYTHONDONTWRITEBYTECODE="1"),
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
                "print('ALL CHECKS PASSED. Report written')\n",
                encoding="utf-8",
            )
            step_bad, summary_bad = vcb.run_runtime2d_integration(
                clean_src=clean_src,
                rt2d_out=root / "rt2d_bad",
                log_dir=root / "logs_bad",
                env=dict(os.environ, PYTHONDONTWRITEBYTECODE="1"),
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
                "print('ALL CHECKS PASSED. Report written')\n",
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
