"""End-to-end Emscripten WASM acceptance verifier for TASK-005-11 (QA-01..03, ADR-0021)."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
FIXTURE_DIR = HERE / "fixture_project"
QA_CLI_DIR = ROOT / "tools" / "qa_cli"
QA_CLI = QA_CLI_DIR / "nova_qa.py"

if str(QA_CLI_DIR) not in sys.path:
    sys.path.insert(0, str(QA_CLI_DIR))

from qa_core.runner import audit_link_map, build_toolchain_env, run_argv, validate_png_bytes

DEFAULT_OUTPUT = Path("C:/AA/.temp/NovaEngine/TASK-005-11/qa-20261215")
REQUIRED_CPP_FLAGS = ("-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-fno-exceptions", "-fno-rtti", "-ffp-contract=off")
STL_FORBIDDEN_RE = re.compile(
    r"std::(?!(?:atomic(?:_flag)?|memory_order_\w+|move|forward|swap|nothrow|is_[\w]+)\b)|"
    r"#include\s*<(?:vector|map|unordered_map|set|unordered_set|array|string|string_view|memory|"
    r"algorithm|span|functional|optional|variant|tuple|iostream|fstream|sstream|chrono|thread|mutex|list|deque|regex)>"
)


def prepare_output(path: Path) -> Path:
    out = path.resolve()
    repo = ROOT.parent if (ROOT.parent / ".git").exists() else ROOT
    if out.is_relative_to(repo) or repo.is_relative_to(out):
        raise ValueError("--output must be outside the repository root")
    out.mkdir(parents=True, exist_ok=True)
    if any(out.iterdir()):
        raise ValueError("--output must be empty to preserve earlier runs")
    return out


def parse_node_semver(text: str) -> tuple[int, int, int] | None:
    m = re.fullmatch(r"v(\d+)\.(\d+)\.(\d+)(?:-[0-9A-Za-z.-]+)?", text.strip())
    if not m:
        return None
    return int(m.group(1)), int(m.group(2)), int(m.group(3))


def injected_failure(rc: int, stderr: str, output: Path, *, step: str, code: str,
                     cause: str, stage: str | None = None) -> bool:
    """An earlier preflight error must not count as exercising the injected failure."""
    if rc != 2 or output.exists():
        return False
    try:
        error = json.loads(stderr)
        details = error["details"]
        inner = json.loads(details["stderr"])
    except (ValueError, TypeError, KeyError):
        return False
    return (
        error.get("ok") is False and error.get("step") == step and error.get("code") == code
        and details.get("exitCode") == 2
        and isinstance(inner, dict) and inner.get("code") == cause
        and (stage is None or inner.get("stage") == stage)
    )


def published_wasm_runner(publication: Path, cli: dict) -> Path:
    """Check the public files, including both JS loaders' adjacent WASM modules."""
    root = publication.resolve(strict=True)
    if root != publication:
        raise ValueError(f"Unexpected publication location: {root}")

    def artifact(path: Path) -> Path:
        if path.resolve(strict=True) != path or not path.is_file() or not path.stat().st_size:
            raise ValueError(f"Invalid published artifact: {path}")
        return path

    manifest = artifact(root / "qa-build-manifest.json")
    summary = json.loads(manifest.read_text(encoding="utf-8"))
    if summary != cli:
        raise ValueError("QA build manifest differs from CLI output")
    if summary["ok"] is not True or summary["publishedDir"] != str(root) or set(summary["runners"]) != {"wasm"}:
        raise ValueError("Unexpected publication identity or runner set")

    info = summary["runners"]["wasm"]
    directory = root / "bin" / "wasm"
    runner = directory / "nova_qa_runner.js"
    purity = directory / "nova_qa_purity_probe.js"
    link_map = directory / "nova_qa_runner.map"
    for reported, expected in ((info["runnerPath"], runner), (info["purityPath"], purity),
                               (info["linkMapAudit"]["mapPath"], link_map)):
        if reported != str(expected):
            raise ValueError(f"Expected published path {expected}, got {reported!r}")
        artifact(expected)
    for loader in (runner, purity):
        if not loader.read_text(encoding="utf-8").strip():
            raise ValueError(f"Empty JS loader: {loader}")
        module = artifact(loader.with_suffix(".wasm"))
        if not module.read_bytes().startswith(b"\0asm\1\0\0\0"):
            raise ValueError(f"Invalid WASM header: {module}")
    audit = audit_link_map(link_map)
    if not audit["ok"] or audit != info["linkMapAudit"]:
        raise ValueError(f"Published link map failed audit or changed: {audit}")
    return runner


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=DEFAULT_OUTPUT)
    args = parser.parse_args()
    try:
        out = prepare_output(args.output)
    except (OSError, ValueError) as exc:
        parser.error(str(exc))
    logs_dir = out / "logs"
    logs_dir.mkdir(parents=True, exist_ok=True)
    env = build_toolchain_env(out / "tmp")
    (out / "tmp").mkdir(parents=True, exist_ok=True)

    checks: list[dict] = []
    failures: list[str] = []

    def record(ok: bool, msg: str) -> bool:
        checks.append({"ok": bool(ok), "message": msg})
        print(f"{'PASS' if ok else 'FAIL'} {msg}", flush=True)
        if not ok:
            failures.append(msg)
        return bool(ok)

    def logged(name: str, argv: list[str], cwd: Path = ROOT, timeout: int = 360) -> tuple[int, str, str]:
        rc, stdout, stderr = run_argv(argv, cwd=cwd, env=env, timeout=timeout)
        (logs_dir / f"{name}.log").write_text(
            f"argv: {json.dumps(argv)}\nexit: {rc}\n--- stdout ---\n{stdout}\n--- stderr ---\n{stderr}\n",
            encoding="utf-8",
            newline="\n",
        )
        return rc, stdout, stderr

    # ---- 1. Toolchain versions ----
    tool_versions: dict[str, str] = {"python": sys.version.split()[0]}
    for key, argv, needle in (
        ("em++", ["em++", "--version"], "3.1.41"),
        ("node", ["node", "--version"], None),
        ("cmake", ["cmake", "--version"], "cmake version"),
        ("ninja", ["ninja", "--version"], "."),
    ):
        rc, stdout, stderr = logged(f"ver_{key.replace('+', 'p')}", argv, cwd=out)
        first = (stdout + stderr).strip().splitlines()[0] if (stdout + stderr).strip() else ""
        tool_versions[key] = first
        if key == "node":
            node_sv = parse_node_semver(first)
            ok = rc == 0 and node_sv is not None and node_sv >= (20, 0, 0)
        else:
            ok = rc == 0 and needle in (stdout + stderr)
        record(ok, f"toolchain {key}: {first}")

    # ---- 2. Zero-STL static scan on tests/authoring/ ----
    cpp_files = sorted([*HERE.glob("*.hpp"), *HERE.glob("*.cpp")])
    stl_hits = []
    for path in cpp_files:
        m = STL_FORBIDDEN_RE.search(path.read_text(encoding="utf-8"))
        if m:
            stl_hits.append(f"{path.name}: {m.group(0)}")
    record(len(cpp_files) >= 4 and not stl_hits, f"zero-STL scan tests/authoring/ files={len(cpp_files)} violations={len(stl_hits)}")

    # ---- 3. Python unit tests for tools/qa_cli ----
    rc, ut_out, ut_err = logged("qa_cli_unittest", [sys.executable, "-B", "-m", "unittest", str(QA_CLI_DIR / "test_qa_cli.py"), "-v"])
    record(rc == 0 and "OK" in (ut_out + ut_err), f"tools/qa_cli/test_qa_cli.py exit={rc}")

    # ---- 4. QA-01: Clean local build (baker + project_builder + WASM headless runner) ----
    # The authoring fixture uses interpreted daScript for live rule changes.
    build_cmd = [
        sys.executable, "-B", str(QA_CLI), "build", "--project", str(FIXTURE_DIR),
        "--targets", "wasm", "--cook-profile", "web_webgl2", "--export-profile", "release-2d-web-source",
    ]
    build_pub = out / "qa01_build"
    rc, b_out, b_err = logged(
        "qa01_build",
        [*build_cmd, "--out", str(build_pub)],
        timeout=720,
    )
    if not record(rc == 0, f"QA-01 local build exit={rc}"):
        print(b_err[-2000:], flush=True)
        return 1
    try:
        build_json = json.loads(b_out)
        wasm_runner = published_wasm_runner(build_pub, build_json)
    except (OSError, ValueError, KeyError, TypeError) as exc:
        record(False, f"QA-01 published WASM verification failed: {exc}")
        return 1
    record(True, "QA-01 CLI and published manifest agree, JS/WASM files readable, published map re-audited")

    # Verify link maps, WASM imports, and purity probes from published build manifest.
    for abi in ("wasm",):
        info = build_json["runners"][abi]
        record(info["linkMapAudit"]["ok"], f"QA-01 {abi} link map ZERO graphics/GPU/window libs ({info['linkMapAudit']['novaLibs']})")
        record(info["importAudit"]["ok"], f"QA-01 {abi} binary import audit clean ({info['importAudit']})")
        record(info["purityOutput"] == "NOVA_QA_PURITY ok leaks=0", f"QA-01 {abi} purity probe ok leaks=0")

    # Verify compile flags & zero-STL symbols on WASM nova_qa_reload_bridge.a via direct standalone inspection build.
    sym_check_dir = out / "flag_audit_wasm"
    rc_cfg, _, _ = logged(
        "flag_audit_cfg",
        ["emcmake", "cmake", "-G", "Ninja", "-S", str(HERE), "-B", str(sym_check_dir),
         "-DCMAKE_BUILD_TYPE=Release",
         "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"],
        cwd=out,
    )
    rc_bld, _, _ = logged(
        "flag_audit_bld",
        ["cmake", "--build", str(sym_check_dir), "--target", "nova_qa_reload_bridge", "--parallel", "6"],
        cwd=out,
    )
    if rc_cfg == 0 and rc_bld == 0:
        cmds = json.loads((sym_check_dir / "compile_commands.json").read_text(encoding="utf-8"))
        own_cmds = [c for c in cmds if Path(c["file"]).resolve().is_relative_to(HERE.resolve())]
        flags_ok = len(own_cmds) == 3 and all(all(f in c["command"].split() for f in REQUIRED_CPP_FLAGS) for c in own_cmds)
        record(flags_ok, f"wasm compile flags verified across {len(own_cmds)} authoring TUs")
        rc_nm, nm_out, _ = logged("flag_audit_nm", ["llvm-nm", "-C", str(sym_check_dir / "libnova_qa_reload_bridge.a")], cwd=out)
        has_stl_sym = bool(re.search(r"std::(?:vector|basic_string|map|unordered_map|function|shared_ptr|unique_ptr)<", nm_out))
        record(rc_nm == 0 and not has_stl_sym, "libnova_qa_reload_bridge.a contains zero STL container symbols")
    else:
        record(False, "compile_commands / llvm-nm audit build succeeded")

    # QA-01 compile-check positive & negative via CLI.
    rc_cc_ok, cc_ok_out, _ = logged(
        "qa01_compile_check_ok",
        [sys.executable, "-B", str(QA_CLI), "compile-check", "--project", str(FIXTURE_DIR), "--runner", str(wasm_runner)],
    )
    cc_ok_json = json.loads(cc_ok_out) if cc_ok_out.strip() else {}
    record(rc_cc_ok == 0 and cc_ok_json.get("ok") is True and cc_ok_json.get("leaks") == 0, "QA-01 compile-check passes on valid fixture")

    rc_cc_bad, _, cc_bad_err = logged(
        "qa01_compile_check_bad",
        [sys.executable, "-B", str(QA_CLI), "compile-check", "--project", str(FIXTURE_DIR),
         "--runner", str(wasm_runner), "--script", str(FIXTURE_DIR / "scripts" / "game_broken.das")],
    )
    cc_bad_json = json.loads(cc_bad_err) if cc_bad_err.strip() else {}
    record(
        rc_cc_bad != 0 and cc_bad_json.get("ok") is False and cc_bad_json.get("diagnostics", [{}])[0].get("line") == 4,
        "QA-01 compile-check rejects broken script with exact line=4 diagnostic",
    )

    # QA-01 deterministic replay (3 repeats on Emscripten WASM/Node).
    qa01_replay_dir = out / "qa01_replay"
    rc_rep, rep_out, rep_err = logged(
        "qa01_replay",
        [
            sys.executable, "-B", str(QA_CLI), "replay",
            "--project", str(FIXTURE_DIR),
            "--runner", str(wasm_runner),
            "--repeats", "3",
            "--capture-provider", "headless",
            "--out", str(qa01_replay_dir),
        ],
    )
    rep_json = json.loads(rep_out) if rc_rep == 0 and rep_out.strip() else {}
    record(
        rc_rep == 0
        and rep_json.get("ok") is True
        and rep_json.get("repeatable") is True
        and rep_json.get("leaks") == 0
        and rep_json.get("captureStatus") == "unsupported_headless"
        and rep_json.get("captureSource") == "none"
        and rep_json.get("gpuReadback") is False
        and rep_json.get("pixels") is None
        and rep_json.get("fabricatedPixels") is False
        and rep_json.get("digests", {}).get("score") == 50
        and rep_json.get("digests", {}).get("vfxAliveParticles", 0) > 0
        and len(list(qa01_replay_dir.glob("*.png"))) == 0,
        f"QA-01 deterministic replay (3x wasm/Node, score=50, headless non-fabrication, hash={rep_json.get('digests', {}).get('stateHash')})",
    )

    # QA-01 negative build tests: failing cook / export step MUST exit non-zero and NOT publish.
    neg_cook_out = out / "qa01_neg_cook"
    rc_nc, _, cook_err = logged(
        "qa01_neg_cook",
        [*build_cmd, "--out", str(neg_cook_out), "--fail-cook"],
    )
    record(
        injected_failure(rc_nc, cook_err, neg_cook_out, step="01_asset_cook", code="asset_cook_failed",
                         cause="interrupted_before_commit"),
        "QA-01 interrupted asset cook stops publication before commit",
    )

    neg_exp_out = out / "qa01_neg_export"
    rc_ne, _, export_err = logged(
        "qa01_neg_export",
        [*build_cmd, "--out", str(neg_exp_out), "--fail-export-stage", "05_plan_generate"],
    )
    record(
        injected_failure(rc_ne, export_err, neg_exp_out, step="02_project_export", code="project_export_failed",
                         cause="injected_mid_stage_failure", stage="05_plan_generate"),
        "QA-01 interrupted 05_plan_generate stops publication",
    )

    # ---- 5. QA-02: Locale switch, hot-reload, restart, software PNGs and GPU capability rejection ----
    qa02_results: dict[str, dict] = {}
    for abi, runner_bin in (("wasm", wasm_runner),):
        # Check the runner directly so the CLI preflight cannot mask a silent downgrade.
        command = ["node", str(runner_bin)]
        rc_gpu, gpu_out, _ = logged(
            f"qa02_gpu_{abi}", [*command, "--mode", "session-qa02", "--capture-provider", "gpu"],
        )
        gpu = json.loads(gpu_out) if gpu_out.strip() else {}
        record(
            rc_gpu == 2 and gpu.get("ok") is False and gpu.get("code") == "UnsupportedPlatform"
            and gpu.get("captureStatus") == "unsupported_gpu" and gpu.get("captureSource") == "none"
            and gpu.get("gpuReadback") is False and "pixels" in gpu and gpu["pixels"] is None,
            f"QA-02 {abi} GPU request rejected without software fallback",
        )

        # 5a. Pure headless QA-02 (no fake pixels!).
        hl_dir = out / f"qa02_headless_{abi}"
        rc_hl, hl_out, _ = logged(
            f"qa02_headless_{abi}",
            [sys.executable, "-B", str(QA_CLI), "session-qa02",
             "--project", str(FIXTURE_DIR), "--runner", str(runner_bin),
             "--out", str(hl_dir), "--capture-provider", "headless"],
        )
        hl_json = json.loads(hl_out) if rc_hl == 0 and hl_out.strip() else {}
        qa02_results[f"headless_{abi}"] = hl_json
        record(
            rc_hl == 0
            and hl_json.get("ok") is True
            and hl_json.get("leaks") == 0
            and hl_json.get("captureStatus") == "unsupported_headless"
            and hl_json.get("captureSource") == "none"
            and hl_json.get("gpuReadback") is False
            and hl_json.get("pixels") is None
            and hl_json.get("archivedFrames") == []
            and len(list(hl_dir.glob("*.png"))) == 0
            and (hl_dir / "input_transcript.json").is_file()
            and (hl_dir / "state_snapshots.json").is_file()
            and hl_json.get("localeSwitch", {}).get("revisionSynced") is True
            and hl_json.get("localeSwitch", {}).get("stalePointerRejected") is True
            and hl_json.get("hotReloadGood", {}).get("scoreAfterMigrate") == 10
            and hl_json.get("hotReloadGood", {}).get("scoreAfterNewHit") == 30
            and hl_json.get("hotReloadGood", {}).get("comboDefault") == 1
            and hl_json.get("hotReloadBad", {}).get("probeRejected") is True
            and hl_json.get("hotReloadBad", {}).get("reloadBatchRolledBack") is True
            and hl_json.get("hotReloadBad", {}).get("oldSessionPlayable") is True
            and hl_json.get("hotReloadBad", {}).get("scoreAfterPostRollbackHit") == 50
            and hl_json.get("restartRoundtrip", {}).get("tickBeforeRestart") == 6
            and hl_json.get("restartRoundtrip", {}).get("localeRestored") is True
            and hl_json.get("restartRoundtrip", {}).get("vfxCleanAfterRestart") is True,
            f"QA-02 {abi} headless session (locale switch, good/bad hot-reload, restart, zero fake PNGs, leaks=0)",
        )

        # 5b. Explicit software rasterizer. These PNGs cannot certify a GPU framebuffer.
        off_dir = out / f"qa02_offscreen_{abi}"
        rc_off, off_out, _ = logged(
            f"qa02_offscreen_{abi}",
            [sys.executable, "-B", str(QA_CLI), "session-qa02",
             "--project", str(FIXTURE_DIR), "--runner", str(runner_bin),
             "--out", str(off_dir), "--capture-provider", "offscreen"],
        )
        off_json = json.loads(off_out) if rc_off == 0 and off_out.strip() else {}
        qa02_results[f"offscreen_{abi}"] = off_json
        f1 = off_dir / "frame_001.png"
        f2 = off_dir / "frame_002.png"
        pngs_ok = False
        if f1.is_file() and f2.is_file():
            i1 = validate_png_bytes(f1.read_bytes())
            i2 = validate_png_bytes(f2.read_bytes())
            pngs_ok = i1["valid"] and i2["valid"] and i1["width"] == 64 and i1["height"] == 32 and i1["sha256"] != i2["sha256"]
        record(
            rc_off == 0
            and off_json.get("ok") is True
            and off_json.get("captureStatus") == "captured_offscreen"
            and off_json.get("captureSource") == "software_offscreen"
            and off_json.get("gpuReadback") is False
            and all(f.get("captureSource") == "software_offscreen" and f.get("gpuReadback") is False
                    for f in off_json.get("archivedFrames", []))
            and off_json.get("leaks") == 0
            and pngs_ok,
            f"QA-02 {abi} archived 2 distinct software RGBA8 PNGs (64x32), no GPU readback",
        )

    # Determinism check: repeat WASM offscreen QA-02 run and confirm identical PNG SHA-256 digests!
    off_dir_repeat = out / "qa02_offscreen_wasm_repeat"
    rc_off2, off2_out, _ = logged(
        "qa02_offscreen_wasm_repeat",
        [sys.executable, "-B", str(QA_CLI), "session-qa02",
         "--project", str(FIXTURE_DIR), "--runner", str(wasm_runner),
         "--out", str(off_dir_repeat), "--capture-provider", "offscreen"],
    )
    off2_json = json.loads(off2_out) if rc_off2 == 0 and off2_out.strip() else {}
    wasm_shas = [f["sha256"] for f in qa02_results["offscreen_wasm"].get("archivedFrames", [])]
    wasm_shas_repeat = [f["sha256"] for f in off2_json.get("archivedFrames", [])]
    record(
        rc_off2 == 0 and len(wasm_shas) == 2 and wasm_shas == wasm_shas_repeat,
        f"QA-02 wasm offscreen PNG SHA-256 deterministic repeat ({wasm_shas[0][:16] if wasm_shas else 'none'} / {wasm_shas[1][:16] if len(wasm_shas) > 1 else 'none'})",
    )

    # ---- 6. QA-03: Reproducible failure report export & deterministic replay (--report) ----
    qa03_dir = out / "qa03_failures"
    qa03_dir.mkdir(parents=True, exist_ok=True)
    scenarios = (
        ("broken_script", "ai_probe.compiler", "res://patch/game.das", 4, "CompileFailed"),
        ("broken_locale", "localization.string_table", "locales/zh-CN_broken.csv", 3, "DuplicateKey"),
        ("replay_divergence", "replay.determinism", "inputs/replay.json", 1, "ReplayDivergence"),
        ("headless_capture", "ai_probe.capture", "runtime://headless_probe", 1, "UnsupportedPlatform"),
    )
    for scenario, exp_mod, exp_res, exp_line, exp_code in scenarios:
        rep_file = qa03_dir / f"failure-report-{scenario}.json"
        rc_ex, ex_out, _ = logged(
            f"qa03_export_{scenario}",
            [sys.executable, "-B", str(QA_CLI), "export-failure",
             "--project", str(FIXTURE_DIR), "--runner", str(wasm_runner),
             "--scenario", scenario, "--out", str(rep_file)],
        )
        rep = json.loads(rep_file.read_text(encoding="utf-8")) if rc_ex == 0 and rep_file.is_file() else {}
        record(
            rc_ex == 0
            and rep.get("scenario") == scenario
            and rep.get("module") == exp_mod
            and rep.get("resourcePath") == exp_res
            and rep.get("line") == exp_line
            and rep.get("errorCode") == exp_code
            and rep.get("buildIdentity") == "nova-m4-authoring-fixture-v1"
            and rep.get("seed") == 42
            and rep.get("inputLogPath") == str((FIXTURE_DIR / "inputs" / "replay.json").resolve())
            and Path(rep["inputLogPath"]).is_file()
            and rep.get("ticks") == 24
            and type(rep.get("tick")) is int and 0 <= rep["tick"] <= rep["ticks"]
            and rep.get("captureStatus") == "unsupported_headless"
            and "pixels" in rep and rep["pixels"] is None
            and rep.get("fabricatedPixels") is False
            and rep.get("leaks") == 0,
            f"QA-03 export {scenario}: module={rep.get('module')} res={rep.get('resourcePath')}:{rep.get('line')} tick={rep.get('tick')} pixels=null",
        )
        if scenario == "replay_divergence" and type(rep.get("tick")) is int:
            mismatched = qa03_dir / "wrong-tick.json"
            mismatched.write_text(json.dumps({**rep, "tick": rep["tick"] - 1}), encoding="utf-8")
            rc_bad, _, bad_err = logged(
                "qa03_replay_wrong_tick",
                [sys.executable, "-B", str(QA_CLI), "replay",
                 "--report", str(mismatched), "--runner", str(wasm_runner),
                 "--out", str(qa03_dir / "wrong_tick"), "--verify-reproduction"],
            )
            bad = json.loads(bad_err) if bad_err.strip() else {}
            record(
                rc_bad == 2 and bad.get("ok") is False
                and bad.get("reproducedIdentically") is False and bad.get("tick") == rep["tick"],
                "QA-03 replay rejects a mismatched failure tick and reports the actual tick",
            )
        if scenario == "broken_script":
            record(rep.get("oldSessionPlayable") is True, "QA-03 broken_script confirms live session stays playable")
        if scenario == "broken_locale":
            record(rep.get("oldLocalePreserved") is True, "QA-03 broken_locale confirms previous locale table preserved")

        # Replay exact failure report via nova_qa.py replay --report on WASM!
        for abi, runner_bin in (("wasm", wasm_runner),):
            rc_rr, rr_out, _ = logged(
                f"qa03_replay_{scenario}_{abi}",
                [sys.executable, "-B", str(QA_CLI), "replay",
                 "--report", str(rep_file), "--runner", str(runner_bin),
                 "--out", str(qa03_dir / f"repro_{scenario}_{abi}"), "--verify-reproduction"],
            )
            rr_json = json.loads(rr_out) if rr_out.strip() else {}
            record(
                rc_rr == 0
                and rr_json.get("reproducedIdentically") is True
                and rr_json.get("captureStatus") == "unsupported_headless"
                and rr_json.get("pixels") is None
                and rr_json.get("fabricatedPixels") is False
                and rr_json.get("leaks") == 0,
                f"QA-03 replay --report {scenario} on {abi} reproduced identically (pixels=null, leaks=0)",
            )

    record(len(list(qa03_dir.rglob("*.png"))) == 0, "QA-03 zero fake PNG pixel files created anywhere under headless failure reports")

    all_ok = not failures and all(c["ok"] for c in checks)
    summary = {
        "result": "PASS" if all_ok else "FAIL",
        "task": "TASK-005-11",
        "workItems": ["QA-01", "QA-02", "QA-03"],
        "outputDir": str(out),
        "checksPassed": sum(1 for c in checks if c["ok"]),
        "checksTotal": len(checks),
        "failures": failures,
        "tools": tool_versions,
        "qa01ReplayDigests": rep_json.get("digests", {}),
        "qa02OffscreenPngSha256": wasm_shas,
        "qa03ScenariosVerified": [s[0] for s in scenarios],
        "gaps": [
            "Headless CLI runs zero graphics/GPU/window libraries; real Vulkan GPU swapchain readback screenshot was not executed in headless mode (explicitly tested via offscreen software Readback provider vs honest UnsupportedPlatform on pure headless).",
            "Physical mobile browser execution is outside headless CLI scope and remains explicitly marked uncertified in project_builder manifests.",
        ],
        "checks": checks,
    }
    (out / "verification_summary.json").write_text(
        json.dumps(summary, indent=2, sort_keys=True) + "\n", encoding="utf-8", newline="\n"
    )
    print("----")
    print(f"checks={summary['checksPassed']}/{summary['checksTotal']} failures={len(failures)}")
    print(f"summary={out / 'verification_summary.json'}")
    print(f"RESULT {summary['result']}")
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
