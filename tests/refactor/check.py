"""Run named local REF test groups in isolated processes. No target device use."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import time
import unittest

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]

# Keep device launchers and manual probes explicit, outside this list.
GROUPS = {
    "checks": (".", "test_check"),
    "baseline": ("baseline", "test_baseline", "test_oracle"),
    "types": ("types", "test_declarations", "test_type_catalog", "test_selection"),
    "data": ("data", "test_source_json", "test_structured_asset", "test_asset_identity",
             "test_card_fixture", "test_structured_graph"),
    "migration": ("data", "test_v05_source", "test_v05_conversion"),
    "load": ("load", "test_load"),
    "load-windows": ("load/windows", "test_build", "test_drive"),
    "pack": ("load/pack", "test_build", "test_ref_delivery"),
    "direct": ("native", "test_link_audit"),
    "desktop-targets": ("native", "test_desktop_targets"),
    "sdk-surface": ("native", "test_sdk_surface"),
    "mixed": ("native/mixed", "test_link_audit"),
    "metrics": ("native/compare", "test_metrics"),
    "scene-install": ("scene", "test_install"),
    "observe": ("session", "test_observe", "test_observe_frame", "test_observe_request"),
    "windows-capture": ("session/windows", "test_build", "test_drive"),
    "recovery-build": ("session/recovery", "test_build"),
    "windows-report": ("targets/windows", "test_windows"),
    "android-timeline": ("targets/android", "test_android.TimelineTests", "test_phone.PhoneTests"),
    "ios-transfer": ("targets/ios", "test_transfer"),
    "web-mapping": ("targets/web", "test_mobile.Lease"),
    "startup": ("startup", "test_startup", "test_recovery"),
    "composition": ("effects/compose", "test_pixels", "test_run"),
    "ui-compare": ("ui/compare", "test_oracle"),
    "fx-compare": ("effects/compare", "test_metrics", "test_run", "test_quality.Rules"),
    "fx-allocation": ("effects/compare/allocation", "test_allocation"),
    "fx-versions": (".", "test_frame_versions"),
    "lab-guards": ("consumer/lab", "test_package", "test_review.Controls"),
    "wake-guards": ("consumer/wake", "test_recovery.Controls", "test_graphics.Controls"),
    "code-guards": ("consumer/sourcekit", "test_export", "test_lesson", "test_replay.Controls",
                    "test_states.Controls", "test_pixels.Controls"),
    "reopen-guards": ("consumer/reopen", "test_project.SavePlan", "test_examples.Examples",
                      "test_pixels.Regions", "test_verify.Exercise",
                      "test_run.Driver.test_command_and_isolation", "test_run.Driver.test_only_expected_handshake",
                      "test_run.Driver.test_no_write_after_project_drift_or_alias",
                      "test_run.Driver.test_installation_checks_both_profiles_and_extra_content",
                      "test_run.Driver.test_offline_refuses_wrong_pin_without_launch"),
    "edit-guards": ("edits", "test_current", "test_preview_pair", "test_merge_live"),
    "preview-controls": ("consumer/preview", "test_check"),
    "edit-regions": ("edits", "test_preview_regions"),
    "flow-scope": ("consumer/portable", "test_scope", "test_portable.KitTests"),
    "flow-client": ("consumer", "test_project", "test_run", "test_sdk"),
    "flow-edit": ("consumer", "test_edit.EditorTests"),
    "flow-oracles": ("acceptance", "test_source.Controls", "test_visual.PixelChecks"),
    "input-oracles": ("acceptance", "test_interactions.Preconditions", "test_stars.StarChecks",
                      "test_viewports.ViewGeometry"),
    "placement-guard": ("edits", "test_placement_intent.DecisionTests"),
    "placement-revise": ("edits", "test_revise_live.Revision.test_permission_and_projection",
                         "test_revise_live.Revision.test_boundaries_and_wrong_pixels",
                         "test_revise_live.Revision.test_only_single_token_may_change",
                         "test_revise_live.Revision.test_wrong_report_is_preserved_without_launch"),
    "placement-select": ("acceptance/placement", "test_select_intent", "test_public"),
    "placement-live": ("acceptance/placement", "test_live"),
    "placement-order": ("acceptance/placement", "test_contrast"),
    "placement-proof": ("acceptance/placement", "test_boundary.RejectionTests", "test_verify_intent.TurnTests",
                        "test_verify_intent.TimelineTests"),
    "trial-actions": ("acceptance/trials", "test_assets", "test_runtime", "test_visuals"),
    "trial-tools": ("acceptance/trials", "test_files", "test_tools", "test_preflight"),
    "trial-loop": ("acceptance/trials", "test_model", "test_loop", "test_schedule", "test_samples"),
    "trial-proof": ("acceptance/trials", "test_study", "test_audit", "test_results", "test_meter",
                    "test_public_demo"),
}

# Offline captures need evidence supplied by the caller. Exclude them from --all.
REPLAYS = {
    "frame": ("load/windows", "test_inspect_frame"),
    "pack-capture": ("load/pack", "test_drive", "test_inspect_pack", "test_pixels"),
    "observation": ("edits", "test_observation"),
    "pair": ("edits", "test_compare_preview"),
    "intent-source": ("edits", "test_placement_intent.PairTests", "test_revise.Revise"),
    "revise": ("edits", "test_revise_live.Revision.test_eight_displays_and_two_commits"),
    "intent-boundary": ("acceptance/placement", "test_boundary.PairTests"),
    "intent-verified": (".", "test_captures.PlacementCapture"),
    "contrast": (".", "test_captures.ChoiceCapture"),
    "intent-rejections": ("acceptance/placement", "test_verify_intent.RecordingTests"),
    "merge": ("edits", "test_verify_merge"),
    "composite": (".", "test_captures.CompositionCapture"),
    "ui-cost": (".", "test_captures.UiCostCapture"),
    "fx-cost": (".", "test_captures.EffectCostCapture"),
    "fx-version-cost": (".", "test_captures.EffectVersionCapture"),
    "allocation": (".", "test_captures.AllocationCapture"),
    "win-business": (".", "test_startup_captures.WindowsGame"),
    "apk-build": (".", "test_startup_captures.AndroidBuild"),
    "ios-host": (".", "test_startup_captures.IosHostOnly"),
    "web-desktop": (".", "test_startup_captures.DesktopBrowser"),
    "web-controls": ("targets/web", "test_web.Replay", "test_mobile.Replay"),
    "browser-activation": ("targets/web", "test_web.Replay", "test_activation.ActivationTests"),
    "activation-repeat": (".", "test_startup_captures.BrowserRepetition"),
    "web-recovery": ("targets/web", "test_cache_probe.CacheTests"),
    "webview-shell": ("targets/web", "test_shell_apk.Offline"),
    "playable-kit": (".", "test_captures.PlayableKit"),
    "wake": ("consumer/wake", "test_capture.Recorded"),
    "wake-kit": ("consumer/wake", "test_capture.SameBuild.test_portable_installed_game"),
    "wake-code": ("consumer/wake", "test_capture.SameBuild.test_original_game_and_the_source_export_match"),
    "wake-reopen": ("consumer/wake", "test_capture.SameBuild.test_asset_exercise_and_window_use_identical_sources_and_frames"),
    "lab-exercise": ("consumer/lab", "test_review.Recorded"),
    "code": ("consumer/sourcekit", "test_replay.Recorded", "test_pixels.Recorded"),
    "code-kit": ("consumer/sourcekit", "test_replay.SameInstallation.test_playable_uses_the_same_13_dependencies_and_11_assets"),
    "code-flow": ("consumer/sourcekit", "test_replay.SameInstallation.test_rebuilt_source_and_byte_preserving_game_captures"),
    "reopen": (".", "test_captures.ReopenCapture"),
    "reopen-kit": (".", "test_captures.ReopenPair.test_kit"),
    "reopen-flow": (".", "test_captures.ReopenPair.test_flow"),
    "reopen-interaction": (".", "test_captures.ReopenPair.test_interaction"),
    "reopen-rejections": ("consumer/reopen", "test_project.Original", "test_examples.Recorded", "test_verify.Actual",
                          "test_pixels.Replay", "test_run.Driver.test_all_saves_transcript_timing_and_tamper"),
    "android-phone": (".", "test_startup_captures.AndroidPhone"),
    "webview-phone": (".", "test_startup_captures.MobileBrowser"),
    "flow-client-replay": (".", "test_captures.StorefrontCapture"),
    "flow-source-replay": ("acceptance", "test_source.RecordingTests"),
    "interaction": (".", "test_captures.InteractionCapture"),
    "interaction-rejections": ("acceptance", "test_interactions.Recording", "test_viewports.RecordedViews"),
    "interaction-saves": ("consumer", "test_save_cycle", "test_interact"),
}
REQUIRES = {
    "frame": ("frame",), "pack-capture": ("pack",), "observation": ("frame", "live"),
    "pair": ("pair",), "merge": ("merge",), "composite": ("composite",),
    "intent-source": ("pair",), "intent-boundary": ("pair", "boundary"), "revise": ("revise",),
    "intent-verified": ("intent",), "intent-rejections": ("intent",), "contrast": ("contrast", "intent"),
    "ui-cost": ("ui",), "fx-cost": ("fx",), "allocation": ("allocation",),
    "fx-version-cost": ("fxbase", "fx"),
    "win-business": ("win",), "apk-build": ("apk",), "ios-host": ("ioshost",),
    "web-desktop": ("web",), "web-controls": ("web",), "playable-kit": ("kit",),
    "browser-activation": ("activation",), "activation-repeat": ("activation", "repeat"),
    "web-recovery": ("activation", "cache"), "webview-shell": ("shell",),
    "android-phone": ("apk", "phone"), "webview-phone": ("web", "webview"),
    "wake": ("wake",), "wake-kit": ("wake", "kit"),
    "wake-code": ("wake", "code"), "wake-reopen": ("wake", "reopen"),
    "lab-exercise": ("code",),
    "code": ("code",), "code-kit": ("code", "kit"), "code-flow": ("code", "flow"),
    "reopen": ("reopen",), "reopen-rejections": ("reopen",),
    "reopen-kit": ("reopen", "kit"), "reopen-flow": ("reopen", "flow"),
    "reopen-interaction": ("reopen", "interaction"),
    "flow-client-replay": ("flow",), "flow-source-replay": ("flow",),
    "interaction": ("interaction",), "interaction-rejections": ("interaction",),
    "interaction-saves": ("interaction",),
}
KINDS = frozenset(kind for required in REQUIRES.values() for kind in required)
RECORDS = {kind: "summary.json" for kind in KINDS}
RECORDS.update(win="result.json", apk="build.json", ioshost="result.json", web="events.jsonl",
               activation="events.jsonl", repeat="events.jsonl", cache="events.jsonl", shell="build.json")


def unchanged(path: Path, expected: str) -> bool:
    try:
        return fingerprint(path) == expected
    except OSError:
        return False


def archives_for(options, out: Path) -> dict:
    archives = {}
    for kind, directory, expected in options:
        if kind not in KINDS or kind in archives:
            raise ValueError(f"unknown or duplicate recording: {kind}")
        path = Path(directory).resolve()
        if out.is_relative_to(path):
            raise ValueError(f"output overlaps recording: {path}")
        if not unchanged(path / RECORDS[kind], expected.lower()):
            raise ValueError(f"wrong {kind} {RECORDS[kind]} digest: {path}")
        archives[kind] = {"path": str(path), "file": RECORDS[kind], "sha256": expected.lower()}
    # No incomplete, unused argument may silently pass alongside a different valid replay.
    consumed = {kind for required in REQUIRES.values() if set(required) <= archives.keys() for kind in required}
    if missing := archives.keys() - consumed:
        raise ValueError("incomplete recording set for " + ", ".join(sorted(missing)) + " (see --list)")
    return archives


def save(path: Path, data: object) -> None:
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(data, stream, ensure_ascii=False, indent=2, allow_nan=False)
        stream.write("\n")


def fingerprint(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def test_paths(name: str) -> dict[str, Path]:
    location, *modules = (GROUPS | REPLAYS)[name]
    return {m: HERE / location / (m.split(".", 1)[0] + ".py") for m in modules}


def plan_inputs(selected) -> dict[str, str]:
    paths = {path for name in selected for path in test_paths(name).values()}
    paths.add(Path(__file__).resolve())
    return {path.relative_to(ROOT).as_posix(): fingerprint(path) for path in sorted(paths)}


def test_drift(planned, results):
    # A test may have changed before its own child started or after it exited.
    # Also check the child's digest to catch a different version since restored.
    changed = {path for path, pin in planned.items() if not unchanged(ROOT / path, pin)}
    for group in results:
        for item in group["result"].get("inputs", ()):
            if planned.get(item["path"]) != item["sha256"]:
                changed.add(item["path"])
    return sorted(changed)


def run_group(name: str, root: Path) -> int:
    modules = test_paths(name)
    sys.path.insert(0, str(next(iter(modules.values())).parent))
    inputs = [{"path": path.relative_to(ROOT).as_posix(), "sha256": fingerprint(path)}
              for path in modules.values()]
    if name == "web-controls":
        # The existing CLI readers accept the same desktop recording for both
        # negative suites. Their mutations stay in memory, including WebView.
        import test_web
        import test_mobile
        test_web.Replay.out = test_mobile.Replay.desktop = Path(os.environ["NOVA_REF_WEB_ROOT"])
        test_web.Replay.pin = test_mobile.Replay.desktop_pin = os.environ["NOVA_REF_WEB_PIN"]
    elif name == "web-recovery":
        import test_cache_probe
        test_cache_probe.CacheTests.args = argparse.Namespace(
            source=Path(os.environ["NOVA_REF_ACTIVATION_ROOT"]), pin=os.environ["NOVA_REF_ACTIVATION_PIN"],
            out=Path(os.environ["NOVA_REF_CACHE_ROOT"]), replay=os.environ["NOVA_REF_CACHE_PIN"], expect="repair")
    elif name == "webview-shell":
        # An isolated in-memory phone checks cleanup using the archived shell APK.
        import test_shell_apk
        test_shell_apk.Offline.build = Path(os.environ["NOVA_REF_SHELL_ROOT"])
        test_shell_apk.Offline.pin = os.environ["NOVA_REF_SHELL_PIN"]
        test_shell_apk.Offline.work = root / "tmp"
    elif name == "browser-activation":
        import test_web
        import test_activation
        test_web.Replay.out = test_activation.ActivationTests.out = Path(os.environ["NOVA_REF_ACTIVATION_ROOT"])
        test_web.Replay.pin = test_activation.ActivationTests.pin = os.environ["NOVA_REF_ACTIVATION_PIN"]
    elif name == "intent-boundary":
        import test_boundary
        test_boundary.ARGS = argparse.Namespace(pair=Path(os.environ["NOVA_REF_PAIR_ROOT"]),
                                                record=Path(os.environ["NOVA_REF_BOUNDARY_ROOT"]),
                                                pin=os.environ["NOVA_REF_BOUNDARY_PIN"])
    suites = []
    for module, path in modules.items():
        suite = unittest.defaultTestLoader.loadTestsFromName(module)
        if suite.countTestCases() == 0:
            raise RuntimeError(f"no tests in {path}")
        suites.append(suite)
    result = unittest.TextTestRunner(verbosity=2).run(unittest.TestSuite(suites))
    changed = [item["path"] for item in inputs
               if not (ROOT / item["path"]).is_file() or fingerprint(ROOT / item["path"]) != item["sha256"]]
    data = {"name": name, "inputs": inputs, "changedTests": changed, "ran": result.testsRun,
            "skipReasons": [{"test": test.id(), "reason": why} for test, why in result.skipped],
            "skipped": len(result.skipped), "errors": len(result.errors),
            "failures": len(result.failures), "expectedFailures": len(result.expectedFailures),
            "unexpectedSuccesses": len(result.unexpectedSuccesses)}
    save(root / "tests.json", data)
    return 0 if result.wasSuccessful() else 1


def evaluate(name: str, code: int, report: dict) -> str:
    if code != 0 or report.get("name") != name:
        return "failed"
    if any(report.get(key) != 0 for key in ("failures", "errors", "unexpectedSuccesses")):
        return "failed"
    if report.get("changedTests") or not report.get("ran") or report.get("skipped") or report.get("expectedFailures"):
        return "incomplete"
    return "passed"


def execute(name: str, out: Path, types: Path | None = None, *, archives: dict | None = None) -> dict:
    target = out / name
    target.mkdir()
    temp = target / "tmp"
    temp.mkdir()
    env = dict(os.environ, TMP=str(temp), TEMP=str(temp), TMPDIR=str(temp),
               PYTHONDONTWRITEBYTECODE="1", PYTHONUTF8="1",
               DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE="true")
    if types is not None:
        env["NOVA_REF_TYPES"] = str(types)
    for kind in REQUIRES.get(name, ()):
        item = archives[kind]
        prefix = f"NOVA_REF_{kind.upper()}"
        env[prefix + "_ROOT"] = item["path"]
        env[prefix + "_PIN"] = item["sha256"]
    if name in ("intent-rejections", "revise"):
        kind, = REQUIRES[name]
        for key in ("ROOT", "PIN"):
            env[f"NOVA_{kind.upper()}_{key}"] = env[f"NOVA_REF_{kind.upper()}_{key}"]
    if name == "reopen-rejections":
        record = Path(env["NOVA_REF_REOPEN_ROOT"])
        env["NOVA_REOPEN_PROJECT"] = str(record / "StarlightShop" / "project")
        env["NOVA_REOPEN_EVIDENCE"] = str(record / "evidence")
    if name == "interaction-saves":
        # These are copies in the same sealed run. Do not let a caller's other
        # regression directory or process environment select a different scene.
        env["NOVA_FLOW_INTERACTION"] = env["NOVA_REF_INTERACTION_ROOT"]
        env["NOVA_FLOW_INTERACTION_PIN"] = env["NOVA_REF_INTERACTION_PIN"]
        env["NOVA_FLOW_REGRESSION"] = str(Path(env["NOVA_FLOW_INTERACTION"]) / "regression")
    start = time.perf_counter()
    log = target / "run.log"
    with log.open("xb") as stream:
        process = subprocess.run(
            [sys.executable, "-B", "-X", "utf8", __file__, "--unit", name, "--out", target],
            env=env, cwd=ROOT, stdout=stream, stderr=subprocess.STDOUT, check=False,
        )
    elapsed = time.perf_counter() - start
    try:
        report = json.loads((target / "tests.json").read_text(encoding="utf-8"))
    except (OSError, ValueError):
        report = {}
    return {"group": name, "status": evaluate(name, process.returncode, report),
            "exitCode": process.returncode, "seconds": round(elapsed, 3),
            "log": f"{name}/run.log", "result": report}


def main(args=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--list", action="store_true", help="list test modules")
    group.add_argument("--all", action="store_true", help="include local .NET installation and startup probes")
    group.add_argument("--group", action="append", choices=GROUPS)
    group.add_argument("--replay", action="append", nargs=3, metavar=("KIND", "FOLDER", "SHA256"),
                       help="replay a pinned recording offline (see --list for names and prerequisites)")
    group.add_argument("--unit", choices=GROUPS | REPLAYS, help=argparse.SUPPRESS)
    declaration = parser.add_mutually_exclusive_group()
    declaration.add_argument("--types", type=Path, help="full/types.json from RFTYPE-03 (defaults to NOVA_REF_TYPES)")
    declaration.add_argument("--prepare-cards", action="store_true",
                             help="prepare the test catalog and editable project with local .NET SDK 11")
    parser.add_argument("--out", type=Path, help="new output outside the repository")
    options = parser.parse_args(args)
    if options.list:
        for name, (directory, *modules) in GROUPS.items():
            print(name, " ".join((Path(directory) / (mod.split(".", 1)[0] + ".py")).as_posix() for mod in modules))
        for name, required in REQUIRES.items():
            print("replay", name, "requires", *required)
        for kind in sorted(KINDS):
            print("pin", kind, RECORDS[kind])
        return 0
    if not options.out:
        parser.error("--out is required when running tests")
    out = options.out.resolve()
    if out.is_relative_to(ROOT) or ROOT.is_relative_to(out):
        parser.error("use a separate output directory outside the repository")
    if options.unit:
        return run_group(options.unit, out)
    selected = list(GROUPS) if options.all else options.group
    try:
        archives = archives_for(options.replay or [], out)
    except (ValueError, OSError) as error:
        parser.error(str(error))
    if archives:
        selected = [name for name, required in REQUIRES.items() if set(required) <= archives.keys()]
    if len(selected) != len(set(selected)):
        parser.error("duplicate test group")
    if os.path.lexists(out):
        parser.error("output directory already exists")
    try:
        planned = plan_inputs(selected)
    except OSError as error:
        parser.error(f"cannot read selected test inputs: {error}")
    catalog = options.types
    if options.prepare_cards:
        sys.path.insert(0, str(HERE))
        try:
            from prepare_cards import prepare
        finally:
            del sys.path[0]
        out.mkdir(parents=True)
        try:
            catalog = prepare(out / "cards")
        except (ValueError, OSError, subprocess.SubprocessError) as error:
            parser.error(f"fixture preparation failed: {error}. See {out / 'cards'}")
    elif catalog is None and os.environ.get("NOVA_REF_TYPES") and {
        "data", "migration", "pack", "frame", "pack-capture", "flow-edit", "trial-actions"
    } & set(selected):
        catalog = Path(os.environ["NOVA_REF_TYPES"])
    if catalog is None and ("frame" in archives or "pack" in archives):
        parser.error("frame and pack replay require --types, NOVA_REF_TYPES or --prepare-cards")
    if catalog is not None:
        catalog = catalog.resolve()
        if not catalog.is_file():
            parser.error(f"missing type catalog: {catalog}")
    digest = fingerprint(catalog) if catalog is not None else None
    if not options.prepare_cards:
        out.mkdir(parents=True)
    results = []
    for name in selected:
        record = execute(name, out, catalog, archives=archives) if archives else execute(name, out, catalog)
        results.append(record)
        count = record["result"].get("ran", 0)
        print(f"{name:<20} {record['status']:<12} {count} tests, {record['seconds']}s", flush=True)
    statuses = {item["status"] for item in results}
    changed = test_drift(planned, results)
    if changed:
        statuses.add("incomplete")
        print("Test input changed during this run:", ", ".join(changed), file=sys.stderr)
    stable = catalog is None or unchanged(catalog, digest)
    if not stable:
        statuses.add("incomplete")
        print("Type catalog changed during this run", file=sys.stderr)
    for kind, item in archives.items():
        item["stable"] = unchanged(Path(item["path"]) / item["file"], item["sha256"])
        if not item["stable"]:
            statuses.add("incomplete")
            print(f"{kind} {item['file']} changed during this run", file=sys.stderr)
    code = 1 if "failed" in statuses else 2 if "incomplete" in statuses else 0
    save(out / "summary.json", {
        "scope": "offline recording replay" if archives else "local tests only",
        "recordings": archives,
        "plannedTests": planned,
        "changedTests": changed,
        "python": sys.version,
        "typeCatalog": {"path": str(catalog), "sha256": digest, "stable": stable} if catalog else None,
        "exitCode": code,
        "groups": results,
    })
    return code


if __name__ == "__main__":
    sys.exit(main())
