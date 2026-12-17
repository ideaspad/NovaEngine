"""NovaEngine offline project builder CLI (PKG-01..04, EXPORT-01..08, REL-04).

Subcommands:
  nova_build.py export     --project <dir> --target <target> --profile <profile> --out <dir>
  nova_build.py validate   --manifest <path>
  nova_build.py diff-build --base <manifest1> --new <manifest2>
  nova_build.py checklist  --manifests <m1> [m2 ...] --out <path>
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from nova_builder.manifest import diff_builds, generate_release_checklist, validate_manifest
from nova_builder.pipeline import PipelineError, run_export_pipeline
from nova_builder.profiles import FEATURE_PROFILES, PLATFORM_POLICIES


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="nova_build", description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_exp = sub.add_parser("export", help="Run 9-stage offline build and atomic publish")
    p_exp.add_argument("--project", type=Path, required=True)
    p_exp.add_argument(
        "--target", required=True,
        help=f"Export target ({', '.join(sorted(PLATFORM_POLICIES))}). Retired ADR-0020 targets emit rc=2 migration errors.",
    )
    p_exp.add_argument(
        "--profile", required=True,
        help=f"FeatureProfile ({', '.join(sorted(FEATURE_PROFILES))}). Retired release-2d-minigame-* profiles emit rc=2 migration errors.",
    )
    p_exp.add_argument("--out", type=Path, required=True)
    p_exp.add_argument("--templates", type=Path, default=REPO_ROOT / "templates")
    p_exp.add_argument("--overlay", type=Path, default=None)
    p_exp.add_argument("--signing-key", type=Path, default=None)
    p_exp.add_argument(
        "--compile-native", action="store_true",
        help="Compile and smoke-test the project's Runtime2D WebGL2 WASM package.",
    )
    p_exp.add_argument(
        "--runtime-mode", metavar="runtime-2d",
        help="Web runtime mode (default: runtime-2d). Other platforms support template export only.",
    )
    p_exp.add_argument(
        "--web-script-profile", choices=("interpreter", "nano-aot"), default="interpreter",
        help="Web runtime-2d script delivery profile: 'interpreter' (default full daScript interpreter) "
             "or 'nano-aot' (offline daScript AOT -> .das.cpp + libnova_das_nano.a, zero compiler frontend).",
    )
    p_exp.add_argument("--fail-at-stage", default=None)
    p_exp.add_argument("--stage-logs-dir", type=Path, default=None)
    p_exp.add_argument("--baseline-api-schema", type=Path, default=None,
                       help="Optional baseline api_schema.json for C19-01 backwards-compatibility gate.")
    p_exp.add_argument("--cache-dir", type=Path, default=None,
                       help="Optional isolated build cache directory (fail-closed on corrupt cache).")

    p_val = sub.add_parser("validate", help="Validate build-manifest.json integrity & compliance gates")
    p_val.add_argument("--manifest", type=Path, required=True)
    p_val.add_argument("--strict-licenses", action="store_true")

    p_diff = sub.add_parser("diff-build", help="Compare two build manifests for reproducibility")
    p_diff.add_argument("--base", type=Path, required=True)
    p_diff.add_argument("--new", type=Path, required=True)
    p_diff.add_argument("--raw", action="store_true", help="Compare raw manifests without normalizing timestamps")

    p_chk = sub.add_parser("checklist", help="Generate per-target release readiness checklist (REL-04)")
    p_chk.add_argument("--manifests", type=Path, nargs="+", required=True)
    p_chk.add_argument("--out", type=Path, required=True)

    args = parser.parse_args(argv)
    try:
        if args.command == "export":
            res = run_export_pipeline(
                project_dir=args.project,
                target=args.target,
                profile=args.profile,
                out_dir=args.out,
                templates_root=args.templates,
                overlay_dir=args.overlay,
                signing_key_path=args.signing_key,
                compile_native=args.compile_native,
                runtime_mode=args.runtime_mode,
                web_script_profile=args.web_script_profile,
                fail_at_stage=args.fail_at_stage,
                stage_logs_dir=args.stage_logs_dir,
                baseline_api_schema_path=args.baseline_api_schema,
                cache_dir=args.cache_dir,
            )
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0
        if args.command == "validate":
            res = validate_manifest(args.manifest, strict_licenses=args.strict_licenses)
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0 if res["ok"] else 2
        if args.command == "diff-build":
            res = diff_builds(args.base, args.new, normalized=not args.raw)
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0 if res["identical"] else 3
        if args.command == "checklist":
            res = generate_release_checklist(args.manifests)
            args.out.parent.mkdir(parents=True, exist_ok=True)
            args.out.write_text(json.dumps(res, indent=2, sort_keys=True), encoding="utf-8", newline="\n")
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0
        return 1
    except PipelineError as exc:
        err = {"ok": False, "stage": exc.stage, "code": exc.code, "message": exc.message, "details": exc.details}
        print(json.dumps(err, indent=2, sort_keys=True), file=sys.stderr)
        return 2
    except Exception as exc:
        err = {"ok": False, "code": "unexpected_error", "message": str(exc)}
        print(json.dumps(err, indent=2, sort_keys=True), file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
