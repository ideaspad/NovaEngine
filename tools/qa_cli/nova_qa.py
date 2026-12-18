"""NovaEngine local end-to-end headless QA CLI (TASK-005-11 / QA-01..03).

Subcommands (strictly parameterized subprocess calls, ZERO shell=True):
  nova_qa.py build          --project <dir> --out <dir> [--targets wasm]
  nova_qa.py compile-check  --project <dir> --runner <bin> [--script <file>]
  nova_qa.py run            --project <dir> --runner <bin> [--wasm-runner <js>] [--repeats 2]
  nova_qa.py replay         (--project <dir> --runner <bin> | --report <failure-report.json> --runner <bin>)
  nova_qa.py session-qa02   --project <dir> --runner <bin> --out <dir> [--capture-provider headless|offscreen|gpu]
  nova_qa.py export-failure --project <dir> --runner <bin> --scenario <name> --out <report.json>
  nova_qa.py capture-frame      --project <dir> --runner <bin> --capture-provider <headless|offscreen|gpu> [--out <dir>]
  nova_qa.py verify-gpu-capture (--report <gpu-report.json> | --runner <gpu-bin>) [--expected-source gpu_webgl2|gpu_gles3|gpu_vulkan] [--out <dir>]
  nova_qa.py inspect-scene      --project <dir> --runner <bin>
"""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from qa_core.pipeline import QaBuildError, run_headless_build
from qa_core.session import (
    capture_rejection,
    export_failure_report,
    replay_from_failure_report,
    run_compile_check,
    run_deterministic_replay,
    run_gpu_capture_verification,
    run_qa02_session,
)


def _emit(payload: dict, *, err: bool = False) -> None:
    stream = sys.stderr if err else sys.stdout
    if hasattr(stream, "reconfigure"):
        stream.reconfigure(encoding="utf-8", errors="replace")
    print(json.dumps(payload, indent=2, sort_keys=True, ensure_ascii=False), file=stream)


def _add_capture_provider(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--capture-provider", choices=("headless", "offscreen", "gpu"), default="headless",
        help="headless: no pixels. offscreen: software test PNG. gpu: require GPU readback (unsupported by this runner).",
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="nova_qa", description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_build = sub.add_parser("build", help="Local QA-01 build (baker + project_builder + headless runner)")
    p_build.add_argument("--project", type=Path, required=True)
    p_build.add_argument("--out", type=Path, required=True)
    p_build.add_argument("--targets", default="wasm", help="Headless QA runner (wasm), independent of the package target")
    p_build.add_argument("--export-target", default="web", help="Game package target: web (default), android, windows or ios")
    p_build.add_argument("--backend", help="Graphics backend: WebGL2, D3D12, Metal or (required for Android) GLES3 or Vulkan")
    p_build.add_argument("--export-profile", default="release-2d-web-static", help="Export FeatureProfile (default: release-2d-web-static)")
    p_build.add_argument("--cook-profile", help="Optional check against the cook profile inferred from target and backend")
    p_build.add_argument("--fail-cook", action="store_true", help="Negative test: inject asset cook pre-commit failure")
    p_build.add_argument("--fail-export-stage", default=None, help="Negative test: inject project_builder stage failure")

    p_cc = sub.add_parser("compile-check", help="Run LocalProbe static compile-check on project scripts/UI")
    p_cc.add_argument("--project", type=Path, required=True)
    p_cc.add_argument("--runner", type=Path, required=True)
    p_cc.add_argument("--script", type=Path, default=None)
    p_cc.add_argument("--work-dir", type=Path, default=None)

    for cmd_name in ("run", "replay"):
        p_rep = sub.add_parser(cmd_name, help="Deterministic fixed-step headless replay or failure report replay")
        p_rep.add_argument("--project", type=Path, default=None)
        p_rep.add_argument("--report", type=Path, default=None, help="Replay exact failure from failure-report.json")
        p_rep.add_argument("--runner", type=Path, required=True)
        p_rep.add_argument("--wasm-runner", type=Path, default=None)
        p_rep.add_argument("--repeats", type=int, default=2)
        _add_capture_provider(p_rep)
        p_rep.add_argument("--expected-hash", default=None)
        p_rep.add_argument("--out", type=Path, default=None)
        p_rep.add_argument("--verify-reproduction", action="store_true")

    p_qa02 = sub.add_parser("session-qa02", help="Run QA-02 locale switch + hot-reload + restart + archival")
    p_qa02.add_argument("--project", type=Path, required=True)
    p_qa02.add_argument("--runner", type=Path, required=True)
    p_qa02.add_argument("--out", type=Path, required=True)
    _add_capture_provider(p_qa02)

    p_fail = sub.add_parser("export-failure", help="Run QA-03 structured failure injection & export failure-report.json")
    p_fail.add_argument("--project", type=Path, required=True)
    p_fail.add_argument("--runner", type=Path, required=True)
    p_fail.add_argument(
        "--scenario",
        choices=("broken_script", "broken_locale", "replay_divergence", "headless_capture"),
        required=True,
    )
    p_fail.add_argument("--out", type=Path, required=True)
    p_fail.add_argument("--work-dir", type=Path, default=None)

    p_cap = sub.add_parser("capture-frame", help="Request a capture with explicit pixel provenance")
    p_cap.add_argument("--project", type=Path, required=True)
    p_cap.add_argument("--runner", type=Path, required=True)
    _add_capture_provider(p_cap)
    p_cap.add_argument("--out", type=Path, default=None)

    p_gpu = sub.add_parser("verify-gpu-capture", help="Verify PROBE-08 real hardware GPU capture correlation and provenance")
    p_gpu.add_argument("--report", type=Path, default=None, help="JSON capture report produced by a hardware GPU runner")
    p_gpu.add_argument("--runner", type=Path, default=None, help="Hardware GPU runner executable producing JSON capture payload")
    p_gpu.add_argument("--expected-source", choices=("gpu_vulkan", "gpu_webgl2", "gpu_metal", "gpu_d3d12", "gpu_gles3"), default=None)
    p_gpu.add_argument("--out", type=Path, default=None)

    p_ins = sub.add_parser("inspect-scene", help="Run deterministic replay and emit semantic scene/digest summary")
    p_ins.add_argument("--project", type=Path, required=True)
    p_ins.add_argument("--runner", type=Path, required=True)
    p_ins.add_argument("--out", type=Path, default=None)

    args = parser.parse_args(argv)

    try:
        if args.command == "build":
            targets = tuple(t.strip() for t in args.targets.split(",") if t.strip())
            if "native" in targets:
                _emit(
                    {
                        "ok": False,
                        "step": "00_preflight",
                        "code": "retired_target_adr0021",
                        "message": "Legacy 'native' runner retired under ADR-0021; use --targets wasm. Windows packages use --export-target windows",
                        "details": {"targets": list(targets), "adr": "ADR-0021", "recommendedTarget": "wasm"},
                    },
                    err=True,
                )
                return 2
            if args.cook_profile == "windows_vulkan":
                _emit(
                    {
                        "ok": False,
                        "step": "00_preflight",
                        "code": "retired_cook_profile_adr0021",
                        "message": "Cook profile 'windows_vulkan' retired under ADR-0021; Windows requires windows_d3d12",
                        "details": {"cookProfile": args.cook_profile, "adr": "ADR-0021", "recommendedProfile": "windows_d3d12"},
                    },
                    err=True,
                )
                return 2
            res = run_headless_build(
                project_dir=args.project,
                out_dir=args.out,
                targets=targets,
                export_target=args.export_target,
                export_profile=args.export_profile,
                backend=args.backend,
                cook_profile=args.cook_profile,
                fail_cook=args.fail_cook,
                fail_export_stage=args.fail_export_stage,
            )
            _emit(res)
            return 0

        if args.command == "compile-check":
            rc, res = run_compile_check(
                project_dir=args.project,
                runner_path=args.runner,
                script_override=args.script,
                work_dir=args.work_dir,
            )
            _emit(res, err=(rc != 0))
            return rc

        if args.command in ("run", "replay"):
            if args.report is not None:
                if rejection := capture_rejection(args.capture_provider):
                    _emit(rejection, err=True)
                    return 2
                rc, res = replay_from_failure_report(
                    report_path=args.report,
                    runner_path=args.runner,
                    work_dir=args.out,
                    verify_reproduction=args.verify_reproduction,
                )
                _emit(res, err=(rc != 0))
                return rc
            if args.project is None:
                _emit({"ok": False, "error": "either --project or --report is required"}, err=True)
                return 2
            rc, res = run_deterministic_replay(
                project_dir=args.project,
                native_runner=args.runner,
                wasm_runner=args.wasm_runner,
                repeats=args.repeats,
                capture_provider=args.capture_provider,
                expected_hash=args.expected_hash,
                out_dir=args.out,
            )
            _emit(res, err=(rc != 0))
            return rc

        if args.command == "session-qa02":
            rc, res = run_qa02_session(
                project_dir=args.project,
                runner_path=args.runner,
                out_dir=args.out,
                capture_provider=args.capture_provider,
            )
            _emit(res, err=(rc != 0))
            return rc

        if args.command == "export-failure":
            rc, res = export_failure_report(
                project_dir=args.project,
                runner_path=args.runner,
                scenario=args.scenario,
                report_path=args.out,
                work_dir=args.work_dir,
            )
            _emit(res, err=(rc != 0))
            return rc

        if args.command == "verify-gpu-capture":
            rc, res = run_gpu_capture_verification(
                report_path=args.report,
                runner_path=args.runner,
                out_dir=args.out,
                expected_source=args.expected_source,
            )
            _emit(res, err=(rc != 0))
            return rc

        if args.command in ("capture-frame", "inspect-scene"):
            provider = args.capture_provider if args.command == "capture-frame" else "headless"
            rc, res = run_deterministic_replay(
                project_dir=args.project,
                native_runner=args.runner,
                repeats=1,
                capture_provider=provider,
                out_dir=args.out,
            )
            _emit(res, err=(rc != 0))
            return rc

        return 1
    except QaBuildError as exc:
        _emit(
            {"ok": False, "step": exc.step, "code": exc.code, "message": exc.message, "details": exc.details},
            err=True,
        )
        return 2
    except Exception as exc:
        _emit({"ok": False, "code": "unexpected_error", "message": str(exc)}, err=True)
        return 2


if __name__ == "__main__":
    sys.exit(main())
