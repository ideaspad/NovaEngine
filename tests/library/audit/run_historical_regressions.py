"""Replay the original SPEC-010 Web and Android assertions on explicitly pinned rebuilds."""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import sys
import unittest
import zipfile
import zlib

import historical_inputs as inputs


WEB_CASES = (
    "test_web_shipping_isolation.FrozenB3LiveWebShippingIsolationTests."
    "test_frozen_web_shipping_native_and_managed_live_isolation_audit",
    "test_web_shipping_isolation.FrozenB3LiveWebShippingIsolationTests."
    "test_frozen_web_development_packages_caught_as_negative_controls",
    "test_cdp_capture.TestSessionAssemblyAndPinning.test_real_frozen_b3_matrix_binds_when_present",
    "test_ios_safari.IosSafariHarnessTests.test_real_frozen_b3_matrix_binds_when_present",
    "test_mobile_matrix.MobileMatrixAggregatorTests.test_live_readonly_frozen_b3_matrix_reports_honest_blocked",
    "test_mobile_web.MobileWebVerificationTests.test_real_frozen_b3_matrix_binds_when_present",
    "test_preflight.LiveFrozenB3PreflightTests.test_readonly_live_preflight_against_frozen_b3_matrix",
    "test_touch_rotation_lifecycle.TouchRotationLifecycleTests.test_real_frozen_b3_matrix_binds_when_present",
    "test_webgl2_capabilities.MobileWebGL2CapabilityTests.test_real_frozen_b3_matrix_binds_when_present",
)
ANDROID_CASES = (
    "test_android_matrix.AndroidMatrixIntegrationAndNegativeTests.test_optional_real_lbship04_android_apks_if_present",
    "test_build_matrix.BuildMatrixLiveReadOnlyDryRunTests.test_optional_readonly_dry_run_and_compare_dir_against_real_novaruns",
    "test_managed_footprint.ManagedFootprintAuditorTests.test_live_readonly_lbship04_android_apks",
    "test_exception.AndroidManagedDiagnosticTests.test_optional_real_android_managed_package_unpack",
    "test_binary_surface.LiveAndroidApkSmokeTests.test_live_android_apks_read_only_smoke",
)


def run(web, android):
    # Standalone process. Only CLI-selected suites may opt in here.
    names, selection, validators = [], {}, []
    for values, keys, cases, validate in (
        (web, inputs.WEB_ENV, WEB_CASES, inputs.web_inputs),
        (android, inputs.ANDROID_ENV, ANDROID_CASES, inputs.android_inputs),
    ):
        for name in keys:
            os.environ.pop(name, None)
        if values:
            selection.update(zip(keys, values, strict=True))
            validators.append(validate)
            names.extend(cases)
    os.environ.update(selection)
    for validate in validators:
        validate()

    platform = inputs.LIBRARY / "platform"
    sys.path[:0] = [str(platform / name) for name in ("web", "mobile_web", "android")]
    suite = unittest.defaultTestLoader.loadTestsFromNames(names)
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    for validate in validators:
        validate()
    passed = result.wasSuccessful() and not result.skipped and result.testsRun == len(names)
    return {"scope": "rebuilt", "originalFrozenBytesVerified": False, "deviceExecution": "not_run",
            "selection": selection, "tests": names, "ran": result.testsRun, "skipped": len(result.skipped),
            "status": "PASSED_OFFLINE_ONLY" if passed else "FAILED"}


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--web", nargs=2, metavar=("MATRIX", "SHA256"))
    parser.add_argument("--android", nargs=4, metavar=("RUNS", "RUNS_SHA256", "TOOLS", "TOOLS_SHA256"))
    parser.add_argument("--fingerprint-android", nargs=2, type=Path, metavar=("RUNS", "TOOLS"),
                        help="inventory only, never run tests or trust the resulting digests automatically")
    args = parser.parse_args()
    if bool(args.fingerprint_android) == bool(args.web or args.android):
        parser.error("select --web and/or --android, or inventory separately with --fingerprint-android")
    try:
        if args.fingerprint_android:
            runs, tools = inputs.android_inventory(*args.fingerprint_android)
            print(json.dumps({"scope": "inventory_only", "runsSha256": runs, "toolsSha256": tools}))
            return 0
        report = run(args.web, args.android)
    except (OSError, ValueError, KeyError, TypeError, AttributeError, zipfile.BadZipFile, zlib.error, EOFError) as exc:
        print(json.dumps({"scope": "rebuilt", "status": "REJECTED", "error": str(exc)}))
        return 1
    print(json.dumps(report, indent=2))
    return 0 if report["status"] == "PASSED_OFFLINE_ONLY" else 1


if __name__ == "__main__":
    raise SystemExit(main())
