"""NovaEngine offline project builder CLI (PKG-01..04, EXPORT-01..08, REL-04, C25 DX).

Subcommands:
  nova_build.py init          <out-dir> --name <game_id> [--template minimal|starter-2d] [--force]
  nova_build.py plugin-init   <out-dir> --name <plugin_id> [--force] [--json]
  nova_build.py vfx-init      <out-file> --preset burst_sparks|smoke_plume|hit_flash|weapon_trail [--force] [--json]
  nova_build.py doctor        [--json]
  nova_build.py check         --project <dir> [--json]
  nova_build.py dev           --project <dir> [--interval 0.5] [--once] [--json]
  nova_build.py vfx-preflight --project <dir> [--effect <path>] [--json]
  nova_build.py sdk           pack|verify|upgrade-check ...
  nova_build.py export        --project <dir> --target <target> --profile <profile> --out <dir>
  nova_build.py check-script  --project <dir> --runner <nova_check_script.js or native executable>
  nova_build.py validate      --manifest <path>
  nova_build.py diff-build    --base <manifest1> --new <manifest2>
  nova_build.py checklist     --manifests <m1> [m2 ...] --out <path>
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
# With Python's safe-path mode, another checkout can precede HERE on PYTHONPATH.
if not sys.path or sys.path[0] != str(HERE):
    sys.path.insert(0, str(HERE))

from nova_builder.dev_watch import (
    DevWatchError,
    format_vfx_preflight_report,
    run_dev_watch,
    run_vfx_preflight,
)
from nova_builder.doctor import format_doctor_report, run_doctor
from nova_builder.manifest import diff_builds, generate_release_checklist, validate_manifest
from nova_builder.pipeline import (
    PipelineError,
    format_check_report,
    resolve_release_lock,
    run_export_pipeline,
    run_project_check,
)
from nova_builder.plugin_scaffold import (
    VFX_PRESETS,
    PluginScaffoldError,
    format_plugin_scaffold_report,
    format_vfx_init_report,
    init_vfx_preset,
    scaffold_plugin,
)
from nova_builder.profiles import FEATURE_PROFILES, PLATFORM_POLICIES
from nova_builder.scaffold import TEMPLATES as SCAFFOLD_TEMPLATES
from nova_builder.scaffold import ScaffoldError, format_scaffold_report, scaffold_project
from nova_builder.sdk_pack import (
    VALID_SDK_CHANNELS,
    SdkPackError,
    check_project_upgrade,
    pack_sdk,
    verify_sdk_package,
)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="nova_build", description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_init = sub.add_parser("init", help="Scaffold a self-contained external NovaEngine 2D game project (ADR-0022)")
    p_init.add_argument("out_dir", type=Path, help="Target output directory outside the NovaEngine repository")
    p_init.add_argument("--name", required=True, dest="game_id", help="Safe gameId ([A-Za-z0-9][A-Za-z0-9_-]{0,46})")
    p_init.add_argument(
        "--template",
        choices=SCAFFOLD_TEMPLATES,
        default="starter-2d",
        help="Starter project template (minimal or starter-2d)",
    )
    p_init.add_argument("--force", action="store_true", help="Allow scaffolding into a non-empty directory")
    p_init.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output")

    p_plugin_init = sub.add_parser(
        "plugin-init",
        help="Scaffold a buildable external C99 native NovaEngine plugin project (ADR-0022)",
    )
    p_plugin_init.add_argument("out_dir", type=Path, help="Target output directory outside the NovaEngine repository")
    p_plugin_init.add_argument(
        "--name", required=True, dest="plugin_id",
        help="Safe pluginId ([A-Za-z0-9][A-Za-z0-9_-]{0,46})",
    )
    p_plugin_init.add_argument("--force", action="store_true", help="Allow scaffolding into a non-empty directory")
    p_plugin_init.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output")

    p_vfx_init = sub.add_parser(
        "vfx-init",
        help="Generate a Wave 3 Schema-2 VFX authoring preset outside the NovaEngine repository (ADR-0022)",
    )
    p_vfx_init.add_argument("out_file", type=Path, help="Target .effect.json output path outside the NovaEngine repo")
    p_vfx_init.add_argument(
        "--preset", required=True,
        metavar="|".join(VFX_PRESETS),
        help=f"Preset name ({', '.join(VFX_PRESETS)})",
    )
    p_vfx_init.add_argument("--force", action="store_true", help="Allow overwriting an existing output file")
    p_vfx_init.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output")
    p_vfx_init.add_argument(
        "--effect-compiler", type=Path, default=None,
        help="Optional local nova_vfx_cook_cli (falls back to deterministic pure-Python preset generator when absent)",
    )

    p_doc = sub.add_parser("doctor", help="Inspect local environment toolchains and per-target readiness")
    p_doc.add_argument("--json", action="store_true", dest="as_json", help="Emit structured JSON report")

    p_fast_chk = sub.add_parser(
        "check",
        help="Fast project preflight: manifest, asset path safety, script syntax/entry, locales, and VFX",
    )
    p_fast_chk.add_argument("--project", type=Path, required=True, help="Directory containing nova.project.json")
    p_fast_chk.add_argument("--json", action="store_true", dest="as_json", help="Emit structured JSON diagnostics")
    p_fast_chk.add_argument("--runner", type=Path, default=None, help="Optional local nova_check_script runner")
    p_fast_chk.add_argument(
        "--effect-compiler", type=Path, default=None,
        help="Optional local nova_vfx_cook_cli for deep Schema-1 emitter validation",
    )

    p_dev = sub.add_parser(
        "dev",
        help="Incremental polling project watcher across nova.project.json, scripts/, ui/, locales/, and vfx/",
    )
    p_dev.add_argument("--project", type=Path, required=True, help="Directory containing nova.project.json")
    p_dev.add_argument(
        "--interval", type=float, default=0.5,
        help="Polling interval in seconds (default: 0.5)",
    )
    p_dev.add_argument("--once", action="store_true", help="Run a single validation pass and exit")
    p_dev.add_argument("--json", action="store_true", dest="as_json", help="Emit NDJSON structured events")
    p_dev.add_argument("--runner", type=Path, default=None, help="Optional local nova_check_script runner")
    p_dev.add_argument(
        "--effect-compiler", type=Path, default=None,
        help="Optional local nova_vfx_cook_cli for native VFX preflight",
    )

    p_vfx = sub.add_parser(
        "vfx-preflight",
        help="Run Schema-1/Schema-2 VFX validation and budget preflight across project effects",
    )
    p_vfx.add_argument("--project", type=Path, default=None, help="Project directory containing nova.project.json")
    p_vfx.add_argument(
        "--effect", type=Path, default=None,
        help="Optional single VFX effect JSON path (relative to --project or absolute)",
    )
    p_vfx.add_argument("--tier", type=int, default=0, choices=(0, 1, 2, 3), help="Quality tier 0=high..3=minimal")
    p_vfx.add_argument("--json", action="store_true", dest="as_json", help="Emit structured JSON report")
    p_vfx.add_argument(
        "--effect-compiler", type=Path, default=None,
        help="Optional local nova_vfx_cook_cli (falls back to deterministic pure-Python analyzer when absent)",
    )

    p_sdk = sub.add_parser(
        "sdk",
        help="Formal NovaEngine SDK packaging, integrity verification, and project upgrade compatibility checks",
    )
    sdk_sub = p_sdk.add_subparsers(dest="sdk_command", required=True)

    p_sdk_pack = sdk_sub.add_parser("pack", help="Package a reproducible out-of-tree NovaEngine SDK staging directory")
    p_sdk_pack.add_argument("--out", type=Path, required=True, help="Out-of-tree destination directory")
    p_sdk_pack.add_argument("--repo-root", type=Path, default=REPO_ROOT, help="NovaEngine repository root")
    p_sdk_pack.add_argument("--sdk-version", default=None, help="SDK SemVer override (default: CMakeLists.txt VERSION)")
    p_sdk_pack.add_argument(
        "--channel", default="stable", choices=VALID_SDK_CHANNELS, help="SDK release channel",
    )
    p_sdk_pack.add_argument(
        "--min-engine-version", default=None, help="Minimum supported engine SemVer (default: sdk-version)",
    )
    p_sdk_pack.add_argument("--git-commit", default=None, help="Explicit 40-hex git commit override")
    p_sdk_pack.add_argument("--signing-key", type=Path, default=None, help="Optional Ed25519 signing key JSON")
    p_sdk_pack.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output (default)")

    p_sdk_verify = sdk_sub.add_parser("verify", help="Verify sdk_manifest.json integrity and staged file checksums")
    p_sdk_verify.add_argument("--sdk-manifest", type=Path, required=True, help="Path to staged sdk_manifest.json")
    p_sdk_verify.add_argument(
        "--trusted-public-key", action="append", default=None, help="Trusted Ed25519 public key hex",
    )
    p_sdk_verify.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output (default)")

    p_sdk_up = sdk_sub.add_parser(
        "upgrade-check",
        help="Compare an external project's nova.project.json against an SDK manifest",
    )
    p_sdk_up.add_argument("--sdk-manifest", type=Path, required=True, help="Path to sdk_manifest.json")
    p_sdk_up.add_argument("--project", type=Path, required=True, help="Project directory or nova.project.json path")
    p_sdk_up.add_argument(
        "--strict-pin",
        action="store_true",
        help="Require nova.project.json to explicitly pin sdkVersion (else MigrationRequired)",
    )
    p_sdk_up.add_argument("--json", action="store_true", dest="as_json", help="Emit JSON output (default)")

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
    p_exp.add_argument(
        "--backend", help="Graphics backend (case sensitive). Android requires GLES3 or Vulkan. "
                          "Web, Windows and iOS default to WebGL2, D3D12 and Metal respectively.",
    )
    p_exp.add_argument("--native-package-dir", type=Path,
                       help="New external directory for generated native Runtime2D candidate build inputs.")
    p_exp.add_argument("--out", type=Path, required=True)
    p_exp.add_argument("--templates", type=Path, default=REPO_ROOT / "templates")
    p_exp.add_argument("--overlay", type=Path, default=None)
    p_exp.add_argument("--signing-key", type=Path, default=None)
    p_exp.add_argument(
        "--compile-native", action="store_true",
        help="Compile and smoke-test the project's Runtime2D WebGL2 WASM package.",
    )
    p_exp.add_argument("--spine-vendor-dir", type=Path,
                       help="Admitted Spine 4.2 checkout root for an official compiled Web package")
    p_exp.add_argument(
        "--runtime-mode", metavar="runtime-2d",
        help="Web defaults to runtime-2d. Native targets support static Runtime2D template preparation.",
    )
    p_exp.add_argument(
        "--web-script-profile", choices=("interpreter", "nano-aot"),
        help="Web runtime-2d script delivery profile: 'interpreter' (default full daScript interpreter) "
             "or 'nano-aot' (offline daScript AOT -> .das.cpp + libnova_das_nano.a, zero compiler frontend).",
    )
    p_exp.add_argument("--fail-at-stage", default=None)
    p_exp.add_argument("--stage-logs-dir", type=Path, default=None)
    p_exp.add_argument("--baseline-api-schema", type=Path, default=None,
                       help="Optional baseline api_schema.json for C19-01 backwards-compatibility gate.")
    p_exp.add_argument("--cache-dir", type=Path, default=None,
                       help="Optional isolated build cache directory (fail-closed on corrupt cache).")
    p_exp.add_argument("--effect-compiler", type=Path,
                       help="Host nova_vfx_cook_cli for vfxJson preflight and Effect cooking (overrides NOVA_VFX_COOK_CLI).")

    p_val = sub.add_parser("validate", help="Validate build-manifest.json integrity & compliance gates")
    p_val.add_argument("--manifest", type=Path, required=True)
    p_val.add_argument("--strict-licenses", action="store_true")
    for command in (p_exp, p_val):
        command.add_argument("--toolchain-lock", type=Path, help="Canonical release toolchain lock")
        command.add_argument("--toolchain-sha256", help="Independently approved SHA-256 of the lock")
        command.add_argument("--toolchain-inventory", type=Path, help="Installed host inventory for toolchain verification")

    p_diff = sub.add_parser("diff-build", help="Compare two build manifests for reproducibility")
    p_diff.add_argument("--base", type=Path, required=True)
    p_diff.add_argument("--new", type=Path, required=True)
    p_diff.add_argument("--raw", action="store_true", help="Compare raw manifests without normalizing timestamps")

    p_chk = sub.add_parser("checklist", help="Generate per-target release readiness checklist (REL-04)")
    p_chk.add_argument("--manifests", type=Path, nargs="+", required=True)
    p_chk.add_argument("--out", type=Path, required=True)

    check = sub.add_parser("check-script", help="Compile and bind the configured Runtime2D entry without exporting a game")
    check.add_argument("--project", type=Path, required=True, help="Directory containing nova.project.json")
    check.add_argument("--runner", type=Path, required=True, help="Trusted local nova_check_script binary or Node.js build")

    args = parser.parse_args(argv)
    try:
        if args.command == "init":
            res = scaffold_project(
                args.out_dir,
                game_id=args.game_id,
                template=args.template,
                force=args.force,
            )
            if args.as_json:
                print(json.dumps(res, indent=2, sort_keys=True))
            else:
                print(format_scaffold_report(res))
            return 0
        if args.command == "plugin-init":
            res = scaffold_plugin(
                args.out_dir,
                plugin_id=args.plugin_id,
                force=args.force,
            )
            if args.as_json:
                print(json.dumps(res, indent=2, sort_keys=True))
            else:
                print(format_plugin_scaffold_report(res))
            return 0
        if args.command == "vfx-init":
            res = init_vfx_preset(
                args.out_file,
                preset=args.preset,
                force=args.force,
                effect_compiler=args.effect_compiler,
            )
            if args.as_json:
                print(json.dumps(res, indent=2, sort_keys=True))
            else:
                print(format_vfx_init_report(res))
            return 0
        if args.command == "doctor":
            res = run_doctor()
            if args.as_json:
                print(json.dumps(res, indent=2, sort_keys=True))
            else:
                print(format_doctor_report(res))
            return 0 if res["ok"] else 2
        if args.command == "check":
            res = run_project_check(
                args.project,
                runner=args.runner,
                effect_compiler=args.effect_compiler,
            )
            if args.as_json:
                print(json.dumps(res, indent=2, sort_keys=True))
            else:
                print(format_check_report(res))
            return 0 if res["ok"] else 1
        if args.command == "dev":
            return run_dev_watch(
                args.project,
                interval=args.interval,
                once=args.once,
                as_json=args.as_json,
                runner=args.runner,
                effect_compiler=args.effect_compiler,
            )
        if args.command == "vfx-preflight":
            res = run_vfx_preflight(
                args.project,
                effect_path=args.effect,
                tier=args.tier,
                effect_compiler=args.effect_compiler,
            )
            if args.as_json:
                print(json.dumps(res, indent=2, sort_keys=True))
            else:
                print(format_vfx_preflight_report(res))
            return 0 if res["ok"] else 1
        if args.command == "sdk":
            if args.sdk_command == "pack":
                res = pack_sdk(
                    out_dir=args.out,
                    repo_root=args.repo_root,
                    sdk_version=args.sdk_version,
                    channel=args.channel,
                    min_supported_engine_version=args.min_engine_version,
                    git_commit=args.git_commit,
                    signing_key_path=args.signing_key,
                )
                print(json.dumps(res, indent=2, sort_keys=True))
                return 0
            if args.sdk_command == "verify":
                res = verify_sdk_package(
                    args.sdk_manifest,
                    trusted_public_keys_hex=args.trusted_public_key,
                )
                print(json.dumps(res, indent=2, sort_keys=True))
                return 0 if res["ok"] else 2
            if args.sdk_command == "upgrade-check":
                res = check_project_upgrade(
                    args.sdk_manifest,
                    args.project,
                    strict_pin=args.strict_pin,
                )
                print(json.dumps(res, indent=2, sort_keys=True))
                if res["classification"] == "Compatible":
                    return 0
                if res["classification"] == "MigrationRequired":
                    return 3
                return 2
            return 2
        if args.command == "check-script":
            from nova_builder.check_script import check_project_script

            result = check_project_script(args.project, args.runner)
            print(json.dumps(result, ensure_ascii=True, sort_keys=True))
            if result["ok"]:
                return 0
            return 1 if result["code"] == "script_compile_failed" else 2
        if args.command == "export":
            res = run_export_pipeline(
                project_dir=args.project,
                target=args.target,
                profile=args.profile,
                backend=args.backend,
                native_package_dir=args.native_package_dir,
                toolchain_lock=args.toolchain_lock,
                toolchain_sha256=args.toolchain_sha256,
                toolchain_inventory=args.toolchain_inventory,
                out_dir=args.out,
                templates_root=args.templates,
                overlay_dir=args.overlay,
                signing_key_path=args.signing_key,
                compile_native=args.compile_native,
                spine_vendor_dir=args.spine_vendor_dir,
                runtime_mode=args.runtime_mode,
                web_script_profile=args.web_script_profile,
                fail_at_stage=args.fail_at_stage,
                stage_logs_dir=args.stage_logs_dir,
                baseline_api_schema_path=args.baseline_api_schema,
                cache_dir=args.cache_dir,
                effect_compiler_path=args.effect_compiler,
            )
            print(json.dumps(res, indent=2, sort_keys=True))
            return 0
        if args.command == "validate":
            versions = {}
            inputs = (args.toolchain_lock, args.toolchain_sha256, args.toolchain_inventory)
            if any(item is not None for item in inputs):
                if not all(inputs):
                    raise PipelineError("validate", "invalid_toolchain_lock", "All three toolchain arguments are required")
                raw = args.manifest.read_bytes()
                manifest = json.loads(raw)
                key = manifest.get("toolchainTarget") if isinstance(manifest, dict) else None
                if not isinstance(key, dict) or manifest.get("toolchainLockSha256") != args.toolchain_sha256:
                    raise PipelineError("validate", "invalid_toolchain_lock", "Missing or mismatched manifest toolchain")
                _, versions, _ = resolve_release_lock(
                    *inputs, target=key.get("target"), backend=key.get("backendType"),
                    profile=key.get("profile"), abi=key.get("abi"),
                    official_spine="webSpineVendor" in manifest,
                )
            res = validate_manifest(args.manifest, strict_licenses=args.strict_licenses, **versions)
            if any(item is not None for item in inputs) and raw != args.manifest.read_bytes():
                raise PipelineError("validate", "manifest_changed", "Manifest changed during toolchain validation")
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
    except DevWatchError as exc:
        err = {"ok": False, "stage": args.command, "code": exc.code, "message": exc.message, "details": exc.details}
        print(json.dumps(err, indent=2, sort_keys=True), file=sys.stderr)
        return 2
    except SdkPackError as exc:
        err = {"ok": False, "stage": "sdk", "code": exc.code, "message": exc.message, "details": exc.details}
        print(json.dumps(err, indent=2, sort_keys=True), file=sys.stderr)
        return 2
    except PluginScaffoldError as exc:
        err = {"ok": False, "stage": args.command, "code": exc.code, "message": exc.message, "details": exc.details}
        print(json.dumps(err, indent=2, sort_keys=True), file=sys.stderr)
        return 2
    except ScaffoldError as exc:
        err = {"ok": False, "stage": "init", "code": exc.code, "message": exc.message, "details": exc.details}
        print(json.dumps(err, indent=2, sort_keys=True), file=sys.stderr)
        return 2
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
