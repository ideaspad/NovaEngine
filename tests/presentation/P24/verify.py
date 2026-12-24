"""Out-of-tree verification entrypoint for P24 (Enhanced profile routing, Spine+Compute assembly & re-export).

Usage (PowerShell 5.1):
    python -B tests/presentation/P24/verify.py --output "$env:TEMP\\nova-swarm-p24"

Optional Phase 2 live-artifact verification arguments:
    --common-manifest <path>          Verify a live common-subset export manifest JSON
    --enhanced-manifest <path>        Verify a live enhanced export manifest JSON
    --common-repro-manifest <path>    Second clean build common-subset manifest for V00 determinism check
    --enhanced-repro-manifest <path>  Second clean build enhanced manifest for V00 determinism check
    --shipping-map <path>             Audit a real Shipping linker map / nm dump
    --v01-evidence <path>             Validate the V01 record (a standalone record cannot attest to a game)
    --v01-archive <path> --v01-reviewed-sha256 <digest> --v01-game-manifest <path>
                                      Bind the V01 record to an independently reviewed game capture
"""
from __future__ import annotations

import argparse
import json
import os
from pathlib import Path
import sys
import tempfile
import unittest
from typing import Any

sys.dont_write_bytecode = True
os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tests.presentation.P24.enhanced_routing import (
    audit_shipping_artifacts,
    compare_reexport_profiles,
    validate_enhanced_manifest,
    validate_v01_compute_evidence,
)
from tools.project_builder.nova_builder.hardware_evidence import verify_hardware_archive


def _is_out_of_tree(path: Path, repo_root: Path) -> bool:
    resolved_out = path.resolve()
    resolved_repo = repo_root.resolve()
    git_root = resolved_repo.parent if (resolved_repo.parent / ".git").exists() else resolved_repo
    return not resolved_out.is_relative_to(git_root) and not git_root.is_relative_to(resolved_out)


def _load_json(path: Path) -> Any:
    return json.loads(path.read_text(encoding="utf-8"))


def _review_capture(args):
    archive, pin, manifest = args.v01_archive, args.v01_reviewed_sha256, args.v01_game_manifest
    if not any((archive, pin, manifest)):
        return None
    if not all((archive, pin, manifest, args.v01_evidence)):
        return {"ok": False, "error": "Incomplete V01 game evidence inputs"}
    try:
        return verify_hardware_archive(archive, pin, args.v01_evidence, manifest, validate_v01_compute_evidence)
    except (KeyError, ValueError, TypeError, AttributeError, OSError, IndexError) as exc:
        return {"ok": False, "error": str(exc)}


def run_verification(args: argparse.Namespace) -> dict[str, Any]:
    out_dir: Path = args.output.resolve()
    if not _is_out_of_tree(out_dir, REPO_ROOT):
        raise RuntimeError(f"Output directory must be out-of-tree (outside {REPO_ROOT}): {out_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)

    # 1. Run P24 unittest suite
    loader = unittest.TestLoader()
    suite = loader.discover(start_dir=str(HERE), pattern="test_*.py", top_level_dir=str(REPO_ROOT))
    stream_path = out_dir / "unittest_output.txt"
    with stream_path.open("w", encoding="utf-8") as log_fh:
        runner = unittest.TextTestRunner(stream=log_fh, verbosity=2)
        result = runner.run(suite)

    unit_ok = result.wasSuccessful()
    live_checks: dict[str, Any] = {}
    live_ok = True

    # 2. Optional Phase 2 live manifest / re-export verification
    common_m = _load_json(args.common_manifest) if args.common_manifest else None
    enhanced_m = _load_json(args.enhanced_manifest) if args.enhanced_manifest else None
    common_repro_m = _load_json(args.common_repro_manifest) if args.common_repro_manifest else None
    enhanced_repro_m = _load_json(args.enhanced_repro_manifest) if args.enhanced_repro_manifest else None

    if common_m is not None and enhanced_m is not None:
        cmp_res = compare_reexport_profiles(
            common_m,
            enhanced_m,
            common_repro_manifest=common_repro_m,
            enhanced_repro_manifest=enhanced_repro_m,
        )
        live_checks["reexportComparison"] = cmp_res
        live_ok = live_ok and cmp_res["ok"]
    elif common_m is not None:
        c_res = validate_enhanced_manifest(common_m)
        live_checks["commonManifest"] = c_res
        live_ok = live_ok and c_res["ok"]
    elif enhanced_m is not None:
        e_res = validate_enhanced_manifest(enhanced_m)
        live_checks["enhancedManifest"] = e_res
        live_ok = live_ok and e_res["ok"]

    # 3. Optional live Shipping linker map audit
    if args.shipping_map:
        map_text = args.shipping_map.read_text(encoding="utf-8", errors="replace")
        ship_res = audit_shipping_artifacts(
            profile=args.shipping_profile,
            symbol_text=map_text,
            spine_enabled=args.spine_enabled,
            compute_enabled=args.compute_enabled,
        )
        live_checks["shippingLinkerMap"] = ship_res
        live_ok = live_ok and ship_res["ok"]

    # 4. Optional live V01 Compute capture evidence validation
    verified_capture = _review_capture(args)
    if verified_capture is not None:
        live_checks["v01GameCapture"] = verified_capture
        live_ok = live_ok and verified_capture["ok"]
    if args.v01_evidence:
        ev = _load_json(args.v01_evidence)
        v01_res = validate_v01_compute_evidence(ev)
        live_checks["v01ComputeEvidence"] = v01_res
        live_ok = live_ok and v01_res["ok"]

    overall_ok = unit_ok and live_ok
    live_compute_hardware_verified = bool(overall_ok and verified_capture and verified_capture["ok"])
    report = {
        "package": "P24",
        "status": "PASS" if overall_ok else "FAIL",
        "outDir": str(out_dir),
        "unitTests": {
            "ok": unit_ok,
            "testsRun": result.testsRun,
            "failures": len(result.failures),
            "errors": len(result.errors),
            "skipped": len(result.skipped),
            "logFile": str(stream_path),
        },
        "liveArtifactChecks": live_checks,
        "liveComputeHardwareVerified": live_compute_hardware_verified,
        "releaseAccepted": False,
        "note": (
            "P24 verification FAILED; see unitTests and liveArtifactChecks for exact failures."
            if not overall_ok
            else (
                "Reviewed V01 frame matches the supplied native game and N04 archive."
                if live_compute_hardware_verified
                else "Contract checks passed. A reviewed, artifact-bound game capture is still required."
            )
        ),
    }

    report_path = out_dir / "p24_verify_report.json"
    report_path.write_text(json.dumps(report, indent=2, sort_keys=True, allow_nan=False) + "\n", encoding="utf-8")
    return report


def main() -> int:
    default_out = Path(os.environ.get("TEMP", tempfile.gettempdir())) / "nova-swarm-p24"
    parser = argparse.ArgumentParser(description="P24 Enhanced Profile Routing & Manifest Verifier")
    parser.add_argument("--output", type=Path, default=default_out, help="Out-of-tree output directory")
    parser.add_argument("--common-manifest", type=Path, default=None)
    parser.add_argument("--enhanced-manifest", type=Path, default=None)
    parser.add_argument("--common-repro-manifest", type=Path, default=None)
    parser.add_argument("--enhanced-repro-manifest", type=Path, default=None)
    parser.add_argument("--shipping-map", type=Path, default=None)
    parser.add_argument("--shipping-profile", type=str, default="release-2d-web-static")
    parser.add_argument("--spine-enabled", action="store_true")
    parser.add_argument("--compute-enabled", action="store_true")
    parser.add_argument("--v01-evidence", type=Path, default=None)
    parser.add_argument("--v01-archive", type=Path)
    parser.add_argument("--v01-reviewed-sha256")
    parser.add_argument("--v01-game-manifest", type=Path)
    args = parser.parse_args()

    report = run_verification(args)
    print(json.dumps(report, indent=2, sort_keys=True, allow_nan=False))
    return 0 if report["status"] == "PASS" else 1


if __name__ == "__main__":
    raise SystemExit(main())
