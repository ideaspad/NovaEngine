"""NovaEngine local end-to-end headless QA CLI (TASK-005-11 / QA-01..03).

Subcommands (strictly parameterized subprocess calls, ZERO shell=True):
  nova_qa.py preflight      --project <dir> [--tier 0..3] [--check-runner <bin>] [--effect-compiler <bin>] [--out <dir>]
  nova_qa.py build          --project <dir> --out <dir> [--targets wasm] [--preflight]
  nova_qa.py compile-check  --project <dir> --runner <bin> [--script <file>]
  nova_qa.py run            --project <dir> --runner <bin> [--wasm-runner <js>] [--repeats 2] [--preflight]
  nova_qa.py replay         (--project <dir> --runner <bin> | --report <failure-report.json> --runner <bin>) [--preflight]
  nova_qa.py session-qa02   --project <dir> --runner <bin> --out <dir> [--capture-provider headless|offscreen|gpu] [--preflight]
  nova_qa.py export-failure --project <dir> --runner <bin> --scenario <name> --out <report.json>
  nova_qa.py capture-frame      --project <dir> --runner <bin> --capture-provider <headless|offscreen|gpu> [--out <dir>]
  nova_qa.py verify-gpu-capture (--report <gpu-report.json> | --runner <gpu-bin>) [--expected-source gpu_webgl2|gpu_gles3|gpu_vulkan] [--out <dir>]
  nova_qa.py inspect-scene      --project <dir> --runner <bin>
"""
from __future__ import annotations

import argparse
from contextlib import suppress
import json
import os
from pathlib import Path
import re
import stat
import subprocess
import sys
import tempfile
from typing import Any

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
GIT_ROOT = REPO_ROOT.parent if (REPO_ROOT.parent / ".git").exists() else REPO_ROOT
if not sys.path or sys.path[0] != str(HERE):
    sys.path.insert(0, str(HERE))

from qa_core.pipeline import QaBuildError, run_headless_build, run_project_preflight
from qa_core.session import (
    capture_rejection,
    export_failure_report,
    replay_from_failure_report,
    run_compile_check,
    run_deterministic_replay,
    run_gpu_capture_verification,
    run_qa02_session,
)

MAX_REPEATS = 100
MIN_TIMEOUT_SECONDS = 1
MAX_TIMEOUT_SECONDS = 3600
VALID_FAILURE_SCENARIOS = frozenset({
    "broken_script",
    "broken_locale",
    "replay_divergence",
    "headless_capture",
})
_WIN_RESERVED_NAMES = frozenset({
    "con", "prn", "aux", "nul",
    "conin$", "conout$", "clock$",
    *(f"com{i}" for i in range(0, 10)),
    *(f"lpt{i}" for i in range(0, 10)),
    "com¹", "com²", "com³",
    "lpt¹", "lpt²", "lpt³",
})


class _CliArgumentError(Exception):
    """Raised when CLI parsing or fail-closed argument validation rejects inputs."""

    def __init__(self, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.details = details or {}


class _JsonArgumentParser(argparse.ArgumentParser):
    """ArgumentParser subclass that surfaces CLI errors as structured fail-closed exceptions."""

    def error(self, message: str) -> None:  # type: ignore[override]
        raise _CliArgumentError("invalid_cli_arguments", message)


def _has_control_chars(text: str) -> bool:
    return any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in text)


def _is_windows_reserved_name(segment: str) -> bool:
    cleaned = segment.rstrip(" .")
    if not cleaned:
        return False
    stem = cleaned.split(".", 1)[0].rstrip(" ").lower()
    return stem in _WIN_RESERVED_NAMES


def _is_symlink_or_junction(path: Path) -> bool:
    """Return True if path is a symlink or a Windows NTFS junction/reparse point."""
    try:
        if path.is_symlink():
            return True
    except OSError:
        return True
    isjunction_fn = getattr(os.path, "isjunction", None)
    if callable(isjunction_fn):
        try:
            if isjunction_fn(path):
                return True
        except OSError:
            return True
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    if reparse_flag:
        try:
            st = os.lstat(path)
            if getattr(st, "st_file_attributes", 0) & reparse_flag:
                return True
        except FileNotFoundError:
            return False
        except OSError:
            return True
    return False


def _paths_overlap(a: Path, b: Path) -> bool:
    """Check whether paths a and b are equal or one is an ancestor of the other."""
    norm_a = Path(os.path.normcase(os.path.realpath(a)))
    norm_b = Path(os.path.normcase(os.path.realpath(b)))
    if norm_a == norm_b or norm_a.is_relative_to(norm_b) or norm_b.is_relative_to(norm_a):
        return True
    if os.name == "nt":
        def _stat_contains(root: Path, child: Path) -> bool:
            try:
                root_stat = root.lstat()
            except OSError:
                return False
            for anc in (child, *child.parents):
                try:
                    if os.path.samestat(root_stat, anc.lstat()):
                        return True
                except OSError:
                    continue
            return False
        return _stat_contains(a, b) or _stat_contains(b, a)
    return False


def _paths_overlap_repo(candidate: Path, repo_root: Path) -> bool:
    """Check whether candidate equals or resides inside repo_root (case- and symlink-aware)."""
    norm_cand = Path(os.path.normcase(os.path.realpath(candidate)))
    norm_root = Path(os.path.normcase(os.path.realpath(repo_root)))
    if norm_cand == norm_root or norm_cand.is_relative_to(norm_root):
        return True
    if os.name == "nt":
        try:
            root_stat = repo_root.lstat()
        except OSError:
            return False
        for anc in (candidate, *candidate.parents):
            try:
                if os.path.samestat(root_stat, anc.lstat()):
                    return True
            except OSError:
                continue
    return False


def _assert_disjoint_from_project(out_path: Path | None, project: Path | None, *, name: str) -> None:
    if out_path is None or project is None:
        return
    if _paths_overlap(out_path, project):
        raise _CliArgumentError(
            "project_overlap",
            f"{name} must not overlap --project: {out_path}",
            {"argument": name, "path": str(out_path), "project": str(project)},
        )


def _strip_extended_prefix_for_segments(raw_str: str) -> str:
    if raw_str.startswith("\\\\?\\UNC\\"):
        return raw_str[8:]
    if raw_str.startswith("\\\\?\\"):
        return raw_str[4:]
    return raw_str


def _validate_cli_path(
    raw: Path | str | None,
    *,
    name: str,
    must_be_outside_repo: bool = False,
    expect_dir: bool | None = None,
    must_exist: bool = False,
) -> Path | None:
    """Validate a CLI path argument against NUL/control chars, traversal, symlinks, and repo overlap."""
    if raw is None:
        return None
    raw_str = str(raw)
    if not raw_str or not raw_str.strip():
        raise _CliArgumentError("invalid_path", f"{name} must not be empty", {"argument": name})
    if "\x00" in raw_str or _has_control_chars(raw_str):
        raise _CliArgumentError(
            "invalid_path",
            f"Control or NUL character rejected in {name}",
            {"argument": name},
        )

    cleaned = _strip_extended_prefix_for_segments(raw_str)
    segments = [seg for seg in re.split(r"[\\/]+", cleaned) if seg]
    for idx, seg in enumerate(segments):
        if seg == ".." or seg.strip() == "..":
            raise _CliArgumentError(
                "path_traversal_rejected",
                f"Path traversal segment '..' rejected in {name}: {raw_str!r}",
                {"argument": name, "path": raw_str},
            )
        # Skip drive letter like "C:" on Windows at index 0.
        if idx == 0 and len(seg) == 2 and seg[0].isalpha() and seg[1] == ":":
            continue
        if ":" in seg:
            raise _CliArgumentError(
                "invalid_path",
                f"Alternate data stream or drive-relative segment rejected in {name}: {seg!r}",
                {"argument": name, "segment": seg},
            )
        if seg != "." and seg.endswith((" ", ".")):
            raise _CliArgumentError(
                "invalid_path",
                f"Trailing dot or space rejected in {name}: {seg!r}",
                {"argument": name, "segment": seg},
            )
        if _is_windows_reserved_name(seg):
            raise _CliArgumentError(
                "invalid_path",
                f"Reserved device name rejected in {name}: {seg!r}",
                {"argument": name, "segment": seg},
            )

    path = Path(raw_str)
    if _is_symlink_or_junction(path):
        raise _CliArgumentError(
            "symlink_rejected",
            f"Symlink or junction rejected for {name}: {raw_str}",
            {"argument": name, "path": raw_str},
        )

    if must_be_outside_repo:
        # Check deepest existing ancestor below filesystem root so symlinked output parents are rejected.
        probe = path
        while not probe.exists() and probe != probe.parent:
            probe = probe.parent
        if probe != probe.parent and _is_symlink_or_junction(probe):
            raise _CliArgumentError(
                "symlink_rejected",
                f"Symlink or junction ancestor rejected for {name}: {probe}",
                {"argument": name, "path": raw_str, "ancestor": str(probe)},
            )
        if _paths_overlap_repo(path, REPO_ROOT) or _paths_overlap_repo(path, GIT_ROOT):
            raise _CliArgumentError(
                "in_repo_output",
                f"{name} must be outside repository: {raw_str}",
                {"argument": name, "path": raw_str},
            )

    if must_exist and not path.exists():
        raise _CliArgumentError(
            "missing_path",
            f"{name} does not exist: {raw_str}",
            {"argument": name, "path": raw_str},
        )

    if path.exists():
        if expect_dir is True and not path.is_dir():
            raise _CliArgumentError(
                "invalid_output_path",
                f"{name} must be a directory, got existing file: {raw_str}",
                {"argument": name, "path": raw_str},
            )
        if expect_dir is False and path.is_dir():
            raise _CliArgumentError(
                "invalid_output_path",
                f"{name} must be a file path, got existing directory: {raw_str}",
                {"argument": name, "path": raw_str},
            )
    return path


def _validate_cli_string(
    value: str | None,
    *,
    name: str,
    allow_whitespace_only: bool = False,
) -> str | None:
    if value is None:
        return None
    if "\x00" in value or _has_control_chars(value):
        raise _CliArgumentError(
            "invalid_argument",
            f"Control or NUL character rejected in {name}",
            {"argument": name},
        )
    if not allow_whitespace_only and not value.strip():
        raise _CliArgumentError(
            "invalid_argument",
            f"{name} must not be empty or whitespace-only",
            {"argument": name},
        )
    return value


def _validate_timeout(timeout: int | None) -> int | None:
    if timeout is None:
        return None
    if isinstance(timeout, bool) or not isinstance(timeout, int):
        raise _CliArgumentError("invalid_argument", "--timeout must be an integer")
    if timeout < MIN_TIMEOUT_SECONDS or timeout > MAX_TIMEOUT_SECONDS:
        raise _CliArgumentError(
            "invalid_argument",
            f"--timeout must be between {MIN_TIMEOUT_SECONDS} and {MAX_TIMEOUT_SECONDS} seconds, got {timeout}",
            {"timeout": timeout},
        )
    return timeout


def _unique_json_object_pairs(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    obj: dict[str, Any] = {}
    for key, val in pairs:
        if key in obj:
            raise ValueError(f"duplicate JSON key {key!r}")
        obj[key] = val
    return obj


def _load_strict_json_object(path: Path, *, name: str) -> dict[str, Any]:
    """Read a non-symlink JSON file strictly rejecting duplicate keys and non-object roots."""
    if _is_symlink_or_junction(path):
        raise _CliArgumentError("symlink_rejected", f"Symlink rejected for {name}: {path}", {"argument": name})
    if not path.is_file():
        raise _CliArgumentError("missing_path", f"{name} is not an existing file: {path}", {"argument": name})
    try:
        parsed = json.loads(
            path.read_text(encoding="utf-8-sig"),
            object_pairs_hook=_unique_json_object_pairs,
        )
    except (OSError, ValueError) as exc:
        raise _CliArgumentError(
            "invalid_json_input",
            f"Failed to parse {name}: {exc}",
            {"argument": name, "path": str(path)},
        ) from exc
    if not isinstance(parsed, dict):
        raise _CliArgumentError(
            "invalid_json_input",
            f"{name} root must be a JSON object",
            {"argument": name, "path": str(path)},
        )
    return parsed


def _serialize_json_deterministic(payload: dict[str, Any]) -> str:
    """Serialize a JSON object deterministically (sorted keys, UTF-8, RFC 8259 no NaN/Infinity)."""
    return json.dumps(payload, indent=2, sort_keys=True, ensure_ascii=False, allow_nan=False) + "\n"


def _write_json_report_atomic(report_path: Path, payload: dict[str, Any]) -> Path:
    """Atomically write a deterministic UTF-8 LF JSON report outside the repository."""
    validated = _validate_cli_path(
        report_path,
        name="--report-out",
        must_be_outside_repo=True,
        expect_dir=False,
    )
    assert validated is not None
    encoded = _serialize_json_deterministic(payload).encode("utf-8")
    validated.parent.mkdir(parents=True, exist_ok=True)
    tmp_path: Path | None = None
    try:
        with tempfile.NamedTemporaryFile(
            mode="wb",
            prefix=".nova_qa_report_",
            suffix=".tmp",
            dir=validated.parent,
            delete=False,
        ) as handle:
            tmp_path = Path(handle.name)
            handle.write(encoded)
            handle.flush()
            os.fsync(handle.fileno())
        if _is_symlink_or_junction(validated):
            raise _CliArgumentError(
                "symlink_rejected",
                f"Symlink appeared at --report-out target: {validated}",
                {"path": str(validated)},
            )
        os.replace(tmp_path, validated)
        tmp_path = None
    finally:
        if tmp_path is not None:
            with suppress(OSError):
                tmp_path.unlink()
    return validated


def run_safe_subprocess(
    argv: list[str],
    *,
    cwd: Path,
    env: dict[str, str] | None = None,
    timeout: int = 120,
) -> tuple[int, str, str]:
    """Run an external command safely with shell=False, validated argv, and bounded timeout."""
    if not argv:
        raise ValueError("argv must be non-empty")
    validated_timeout = _validate_timeout(timeout)
    assert validated_timeout is not None
    clean_argv: list[str] = []
    for item in argv:
        s = str(item)
        if "\x00" in s:
            raise ValueError("NUL byte rejected in subprocess argv")
        clean_argv.append(s)
    completed = subprocess.run(
        clean_argv,
        cwd=str(cwd),
        env=env,
        shell=False,
        stdin=subprocess.DEVNULL,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        timeout=validated_timeout,
        check=False,
    )
    stdout = completed.stdout.decode("utf-8", errors="replace").replace("\r\n", "\n")
    stderr = completed.stderr.decode("utf-8", errors="replace").replace("\r\n", "\n")
    return completed.returncode, stdout, stderr


def _emit(payload: dict, *, err: bool = False) -> None:
    stream = sys.stderr if err else sys.stdout
    if hasattr(stream, "reconfigure"):
        with suppress(Exception):
            stream.reconfigure(encoding="utf-8", errors="replace")
    print(json.dumps(payload, indent=2, sort_keys=True, ensure_ascii=False, allow_nan=False), file=stream)


def _finalize(
    rc: Any,
    payload: Any,
    *,
    require_ok_true: bool = True,
    report_out: Path | None = None,
) -> int:
    """Enforce fail-closed exit codes, deterministic serialization, and optional atomic report output."""
    if isinstance(rc, bool) or not isinstance(rc, int) or rc < 0 or rc > 255:
        rc = 2
    if not isinstance(payload, dict):
        payload = {
            "ok": False,
            "code": "invalid_result_payload",
            "message": f"Expected dict result payload, got {type(payload).__name__}",
        }
        rc = 2
    elif rc == 0:
        if require_ok_true and payload.get("ok") is not True:
            payload = {
                **payload,
                "ok": False,
                "code": payload.get("code", "missing_ok_confirmation"),
                "message": payload.get("message", "Command returned exit 0 without ok=true confirmation"),
            }
            rc = 2
        elif not require_ok_true and (payload.get("ok") is False or not payload.get("reportDigestSha256")):
            payload = {
                **payload,
                "ok": False,
                "code": payload.get("code", "incomplete_failure_report"),
                "message": payload.get("message", "Failure report export missing required reportDigestSha256"),
            }
            rc = 2

    # Ensure payload is strictly RFC 8259 JSON-serializable before emitting or writing.
    try:
        _serialize_json_deterministic(payload)
    except (TypeError, ValueError) as exc:
        payload = {
            "ok": False,
            "code": "non_serializable_payload",
            "message": f"Result payload could not be serialized deterministically: {exc}",
        }
        rc = 2

    if report_out is not None:
        try:
            _write_json_report_atomic(report_out, payload)
        except Exception as exc:
            payload = {
                "ok": False,
                "code": getattr(exc, "code", "report_write_failed"),
                "message": f"Failed to write deterministic JSON report: {exc}",
            }
            rc = 2

    _emit(payload, err=(rc != 0))
    return rc


def _add_capture_provider(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--capture-provider", choices=("headless", "offscreen", "gpu"), default="headless",
        help="headless: no pixels. offscreen: software test PNG. gpu: require GPU readback (unsupported by this runner).",
    )


def _add_preflight_options(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--preflight", action="store_true",
        help="Run nova_build fast check + vfx-preflight on --project before runtime QA execution",
    )
    parser.add_argument(
        "--vfx-tier", type=int, default=0, choices=(0, 1, 2, 3),
        help="VFX preflight quality tier 0=high..3=minimal (used with --preflight)",
    )
    parser.add_argument(
        "--effect-compiler", type=Path, default=None,
        help="Optional local nova_vfx_cook_cli for preflight checks",
    )


def _add_common_hardening_options(parser: argparse.ArgumentParser) -> None:
    parser.add_argument(
        "--timeout", type=int, default=None,
        help=f"Optional subprocess timeout in seconds ({MIN_TIMEOUT_SECONDS}..{MAX_TIMEOUT_SECONDS})",
    )
    parser.add_argument(
        "--report-out", type=Path, default=None,
        help="Optional out-of-repo file path to atomically write the deterministic JSON CLI report",
    )


def main(argv: list[str] | None = None) -> int:
    parser = _JsonArgumentParser(prog="nova_qa", description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)

    p_pf = sub.add_parser(
        "preflight",
        help="Run nova_build fast check + vfx-preflight on an external project directory",
    )
    p_pf.add_argument("--project", type=Path, required=True)
    p_pf.add_argument("--tier", type=int, default=0, choices=(0, 1, 2, 3), help="VFX quality tier 0=high..3=minimal")
    p_pf.add_argument("--check-runner", type=Path, default=None, help="Optional local nova_check_script runner")
    p_pf.add_argument("--effect-compiler", type=Path, default=None, help="Optional local nova_vfx_cook_cli")
    p_pf.add_argument("--out", type=Path, default=None, help="Optional out-of-repo directory for preflight_report.json")
    _add_common_hardening_options(p_pf)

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
    _add_preflight_options(p_build)
    _add_common_hardening_options(p_build)

    p_cc = sub.add_parser("compile-check", help="Run LocalProbe static compile-check on project scripts/UI")
    p_cc.add_argument("--project", type=Path, required=True)
    p_cc.add_argument("--runner", type=Path, required=True)
    p_cc.add_argument("--script", type=Path, default=None)
    p_cc.add_argument("--work-dir", type=Path, default=None)
    _add_common_hardening_options(p_cc)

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
        _add_preflight_options(p_rep)
        _add_common_hardening_options(p_rep)

    p_qa02 = sub.add_parser("session-qa02", help="Run QA-02 locale switch + hot-reload + restart + archival")
    p_qa02.add_argument("--project", type=Path, required=True)
    p_qa02.add_argument("--runner", type=Path, required=True)
    p_qa02.add_argument("--out", type=Path, required=True)
    _add_capture_provider(p_qa02)
    _add_preflight_options(p_qa02)
    _add_common_hardening_options(p_qa02)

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
    _add_common_hardening_options(p_fail)

    p_cap = sub.add_parser("capture-frame", help="Request a capture with explicit pixel provenance")
    p_cap.add_argument("--project", type=Path, required=True)
    p_cap.add_argument("--runner", type=Path, required=True)
    _add_capture_provider(p_cap)
    p_cap.add_argument("--out", type=Path, default=None)
    _add_common_hardening_options(p_cap)

    p_gpu = sub.add_parser("verify-gpu-capture", help="Verify PROBE-08 real hardware GPU capture correlation and provenance")
    p_gpu.add_argument("--report", type=Path, default=None, help="JSON capture report produced by a hardware GPU runner")
    p_gpu.add_argument("--runner", type=Path, default=None, help="Hardware GPU runner executable producing JSON capture payload")
    p_gpu.add_argument("--expected-source", choices=("gpu_vulkan", "gpu_webgl2", "gpu_metal", "gpu_d3d12", "gpu_gles3"), default=None)
    p_gpu.add_argument("--out", type=Path, default=None)
    _add_common_hardening_options(p_gpu)

    p_ins = sub.add_parser("inspect-scene", help="Run deterministic replay and emit semantic scene/digest summary")
    p_ins.add_argument("--project", type=Path, required=True)
    p_ins.add_argument("--runner", type=Path, required=True)
    p_ins.add_argument("--out", type=Path, default=None)
    _add_common_hardening_options(p_ins)

    report_out: Path | None = None
    try:
        args = parser.parse_args(argv)
        timeout = _validate_timeout(getattr(args, "timeout", None))
        report_out = _validate_cli_path(
            getattr(args, "report_out", None),
            name="--report-out",
            must_be_outside_repo=True,
            expect_dir=False,
        )

        if args.command == "preflight":
            project = _validate_cli_path(args.project, name="--project", expect_dir=True)
            check_runner = _validate_cli_path(args.check_runner, name="--check-runner", expect_dir=False)
            effect_compiler = _validate_cli_path(args.effect_compiler, name="--effect-compiler", expect_dir=False)
            out_dir = _validate_cli_path(args.out, name="--out", must_be_outside_repo=True, expect_dir=True)
            _assert_disjoint_from_project(out_dir, project, name="--out")
            _assert_disjoint_from_project(report_out, project, name="--report-out")
            assert project is not None
            pf_kwargs: dict[str, Any] = {
                "project_dir": project,
                "tier": args.tier,
                "runner": check_runner,
                "effect_compiler": effect_compiler,
                "out_dir": out_dir,
            }
            if timeout is not None:
                pf_kwargs["timeout"] = timeout
            rc, res = run_project_preflight(**pf_kwargs)
            return _finalize(rc, res, report_out=report_out)

        if args.command == "build":
            project = _validate_cli_path(args.project, name="--project", expect_dir=True)
            out_dir = _validate_cli_path(args.out, name="--out", must_be_outside_repo=True, expect_dir=True)
            effect_compiler = _validate_cli_path(args.effect_compiler, name="--effect-compiler", expect_dir=False)
            _assert_disjoint_from_project(out_dir, project, name="--out")
            _assert_disjoint_from_project(report_out, project, name="--report-out")
            raw_targets = _validate_cli_string(args.targets, name="--targets", allow_whitespace_only=True)
            export_target = _validate_cli_string(args.export_target, name="--export-target")
            export_profile = _validate_cli_string(args.export_profile, name="--export-profile")
            backend = _validate_cli_string(args.backend, name="--backend")
            cook_profile = _validate_cli_string(args.cook_profile, name="--cook-profile")
            fail_export_stage = _validate_cli_string(args.fail_export_stage, name="--fail-export-stage")
            assert project is not None and out_dir is not None and raw_targets is not None
            assert export_target is not None and export_profile is not None

            targets = tuple(t.strip() for t in raw_targets.split(",") if t.strip())
            if "native" in targets:
                return _finalize(
                    2,
                    {
                        "ok": False,
                        "step": "00_preflight",
                        "code": "retired_target_adr0021",
                        "message": "Legacy 'native' runner retired under ADR-0021; use --targets wasm. Windows packages use --export-target windows",
                        "details": {"targets": list(targets), "adr": "ADR-0021", "recommendedTarget": "wasm"},
                    },
                    report_out=report_out,
                )
            if cook_profile == "windows_vulkan":
                return _finalize(
                    2,
                    {
                        "ok": False,
                        "step": "00_preflight",
                        "code": "retired_cook_profile_adr0021",
                        "message": "Cook profile 'windows_vulkan' retired under ADR-0021; Windows requires windows_d3d12",
                        "details": {"cookProfile": cook_profile, "adr": "ADR-0021", "recommendedProfile": "windows_d3d12"},
                    },
                    report_out=report_out,
                )
            res = run_headless_build(
                project_dir=project,
                out_dir=out_dir,
                targets=targets,
                export_target=export_target,
                export_profile=export_profile,
                backend=backend,
                cook_profile=cook_profile,
                fail_cook=args.fail_cook,
                fail_export_stage=fail_export_stage,
                run_preflight=args.preflight,
                vfx_tier=args.vfx_tier,
                effect_compiler=effect_compiler,
            )
            return _finalize(0, res, report_out=report_out)

        if args.command == "compile-check":
            project = _validate_cli_path(args.project, name="--project", expect_dir=True)
            runner = _validate_cli_path(args.runner, name="--runner", expect_dir=False)
            script = _validate_cli_path(args.script, name="--script", expect_dir=False)
            work_dir = _validate_cli_path(args.work_dir, name="--work-dir", must_be_outside_repo=True, expect_dir=True)
            _assert_disjoint_from_project(work_dir, project, name="--work-dir")
            _assert_disjoint_from_project(report_out, project, name="--report-out")
            assert project is not None and runner is not None
            rc, res = run_compile_check(
                project_dir=project,
                runner_path=runner,
                script_override=script,
                work_dir=work_dir,
            )
            return _finalize(rc, res, report_out=report_out)

        if args.command in ("run", "replay"):
            project = _validate_cli_path(args.project, name="--project", expect_dir=True)
            report = _validate_cli_path(args.report, name="--report", expect_dir=False)
            runner = _validate_cli_path(args.runner, name="--runner", expect_dir=False)
            wasm_runner = _validate_cli_path(args.wasm_runner, name="--wasm-runner", expect_dir=False)
            out_dir = _validate_cli_path(args.out, name="--out", must_be_outside_repo=True, expect_dir=True)
            effect_compiler = _validate_cli_path(args.effect_compiler, name="--effect-compiler", expect_dir=False)
            expected_hash = _validate_cli_string(args.expected_hash, name="--expected-hash")
            _assert_disjoint_from_project(out_dir, project, name="--out")
            _assert_disjoint_from_project(report_out, project, name="--report-out")
            assert runner is not None

            if args.repeats < 1 or args.repeats > MAX_REPEATS:
                raise _CliArgumentError(
                    "invalid_argument",
                    f"--repeats must be between 1 and {MAX_REPEATS}, got {args.repeats}",
                    {"repeats": args.repeats},
                )
            if project is not None and report is not None:
                raise _CliArgumentError(
                    "conflicting_arguments",
                    "Specify either --project or --report, not both",
                )
            if rejection := capture_rejection(args.capture_provider):
                return _finalize(2, rejection, report_out=report_out)
            if report is not None:
                report_data = _load_strict_json_object(report, name="--report")
                scenario_val = report_data.get("scenario")
                if not isinstance(scenario_val, str) or scenario_val not in VALID_FAILURE_SCENARIOS:
                    raise _CliArgumentError(
                        "invalid_failure_report",
                        f"Unsupported or missing scenario in failure report: {scenario_val!r}",
                        {"scenario": scenario_val},
                    )
                proj_dir_val = report_data.get("projectDir")
                if not isinstance(proj_dir_val, str):
                    raise _CliArgumentError(
                        "invalid_failure_report",
                        "Failure report missing string projectDir",
                    )
                _validate_cli_path(proj_dir_val, name="report.projectDir", expect_dir=True)
                rc, res = replay_from_failure_report(
                    report_path=report,
                    runner_path=runner,
                    work_dir=out_dir,
                    verify_reproduction=args.verify_reproduction,
                )
                return _finalize(rc, res, report_out=report_out)
            if project is None:
                return _finalize(
                    2,
                    {
                        "ok": False,
                        "code": "missing_required_argument",
                        "error": "either --project or --report is required",
                    },
                    report_out=report_out,
                )
            preflight_report = None
            if args.preflight:
                pf_kwargs = {
                    "project_dir": project,
                    "tier": args.vfx_tier,
                    "effect_compiler": effect_compiler,
                    "out_dir": out_dir,
                }
                if timeout is not None:
                    pf_kwargs["timeout"] = timeout
                pf_rc, preflight_report = run_project_preflight(**pf_kwargs)
                if pf_rc != 0:
                    return _finalize(
                        pf_rc,
                        {
                            "ok": False,
                            "mode": args.command,
                            "step": "00_preflight",
                            "code": "project_preflight_failed",
                            "message": "Project preflight (check + vfx-preflight) failed before runtime QA",
                            "preflight": preflight_report,
                        },
                        report_out=report_out,
                    )
            rc, res = run_deterministic_replay(
                project_dir=project,
                native_runner=runner,
                wasm_runner=wasm_runner,
                repeats=args.repeats,
                capture_provider=args.capture_provider,
                expected_hash=expected_hash,
                out_dir=out_dir,
            )
            if preflight_report is not None and isinstance(res, dict):
                res["preflight"] = preflight_report
            return _finalize(rc, res, report_out=report_out)

        if args.command == "session-qa02":
            project = _validate_cli_path(args.project, name="--project", expect_dir=True)
            runner = _validate_cli_path(args.runner, name="--runner", expect_dir=False)
            out_dir = _validate_cli_path(args.out, name="--out", must_be_outside_repo=True, expect_dir=True)
            effect_compiler = _validate_cli_path(args.effect_compiler, name="--effect-compiler", expect_dir=False)
            _assert_disjoint_from_project(out_dir, project, name="--out")
            _assert_disjoint_from_project(report_out, project, name="--report-out")
            assert project is not None and runner is not None and out_dir is not None

            if rejection := capture_rejection(args.capture_provider):
                return _finalize(2, rejection, report_out=report_out)
            preflight_report = None
            if args.preflight:
                pf_kwargs = {
                    "project_dir": project,
                    "tier": args.vfx_tier,
                    "effect_compiler": effect_compiler,
                    "out_dir": out_dir,
                }
                if timeout is not None:
                    pf_kwargs["timeout"] = timeout
                pf_rc, preflight_report = run_project_preflight(**pf_kwargs)
                if pf_rc != 0:
                    return _finalize(
                        pf_rc,
                        {
                            "ok": False,
                            "mode": "session-qa02",
                            "step": "00_preflight",
                            "code": "project_preflight_failed",
                            "message": "Project preflight (check + vfx-preflight) failed before QA-02 session",
                            "preflight": preflight_report,
                        },
                        report_out=report_out,
                    )
            rc, res = run_qa02_session(
                project_dir=project,
                runner_path=runner,
                out_dir=out_dir,
                capture_provider=args.capture_provider,
            )
            if preflight_report is not None and isinstance(res, dict):
                res["preflight"] = preflight_report
            return _finalize(rc, res, report_out=report_out)

        if args.command == "export-failure":
            project = _validate_cli_path(args.project, name="--project", expect_dir=True)
            runner = _validate_cli_path(args.runner, name="--runner", expect_dir=False)
            out_file = _validate_cli_path(args.out, name="--out", must_be_outside_repo=True, expect_dir=False)
            work_dir = _validate_cli_path(args.work_dir, name="--work-dir", must_be_outside_repo=True, expect_dir=True)
            _assert_disjoint_from_project(out_file, project, name="--out")
            _assert_disjoint_from_project(work_dir, project, name="--work-dir")
            _assert_disjoint_from_project(report_out, project, name="--report-out")
            assert project is not None and runner is not None and out_file is not None
            rc, res = export_failure_report(
                project_dir=project,
                runner_path=runner,
                scenario=args.scenario,
                report_path=out_file,
                work_dir=work_dir,
            )
            return _finalize(rc, res, require_ok_true=False, report_out=report_out)

        if args.command == "verify-gpu-capture":
            report = _validate_cli_path(args.report, name="--report", expect_dir=False)
            runner = _validate_cli_path(args.runner, name="--runner", expect_dir=False)
            out_dir = _validate_cli_path(args.out, name="--out", must_be_outside_repo=True, expect_dir=True)
            if report is not None and runner is not None:
                raise _CliArgumentError(
                    "conflicting_arguments",
                    "Specify either --report or --runner, not both",
                )
            if report is None and runner is None:
                raise _CliArgumentError(
                    "missing_required_argument",
                    "Either --report or --runner is required for verify-gpu-capture",
                )
            if report is not None:
                _load_strict_json_object(report, name="--report")
            rc, res = run_gpu_capture_verification(
                report_path=report,
                runner_path=runner,
                out_dir=out_dir,
                expected_source=args.expected_source,
            )
            return _finalize(rc, res, report_out=report_out)

        if args.command in ("capture-frame", "inspect-scene"):
            project = _validate_cli_path(args.project, name="--project", expect_dir=True)
            runner = _validate_cli_path(args.runner, name="--runner", expect_dir=False)
            out_dir = _validate_cli_path(args.out, name="--out", must_be_outside_repo=True, expect_dir=True)
            _assert_disjoint_from_project(out_dir, project, name="--out")
            _assert_disjoint_from_project(report_out, project, name="--report-out")
            assert project is not None and runner is not None
            provider = args.capture_provider if args.command == "capture-frame" else "headless"
            if rejection := capture_rejection(provider):
                return _finalize(2, rejection, report_out=report_out)
            rc, res = run_deterministic_replay(
                project_dir=project,
                native_runner=runner,
                repeats=1,
                capture_provider=provider,
                out_dir=out_dir,
            )
            return _finalize(rc, res, report_out=report_out)

        return _finalize(
            2,
            {"ok": False, "code": "unknown_command", "message": f"Unknown command: {args.command!r}"},
            report_out=report_out,
        )
    except _CliArgumentError as exc:
        return _finalize(
            2,
            {"ok": False, "code": exc.code, "message": exc.message, "details": exc.details},
            report_out=None,
        )
    except QaBuildError as exc:
        return _finalize(
            2,
            {"ok": False, "step": exc.step, "code": exc.code, "message": exc.message, "details": exc.details},
            report_out=report_out,
        )
    except subprocess.TimeoutExpired as exc:
        return _finalize(
            2,
            {
                "ok": False,
                "code": "subprocess_timeout",
                "message": f"Subprocess timed out after {exc.timeout}s",
                "timeoutSeconds": exc.timeout,
            },
            report_out=report_out,
        )
    except KeyboardInterrupt:
        _emit({"ok": False, "code": "interrupted", "message": "Interrupted by user"}, err=True)
        return 130
    except Exception as exc:
        return _finalize(
            2,
            {"ok": False, "code": "unexpected_error", "message": str(exc)},
            report_out=report_out,
        )


if __name__ == "__main__":
    sys.exit(main())
