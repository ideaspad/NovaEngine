"""The in-process Runtime2D suites and separately launched development WASM programs.

Child programs do not increase the in-process count, CTest inventory or release gate count.
"""
from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re

REQUIRED_SUITES = (
    "TestKernelFixedStepDeterminism",
    "TestInitialLocaleTables",
    "TestInputActionsAndAntiStickyFocusLost",
    "TestLocalizationUiReadbackAndMemory",
    "TestP002TransactionalScriptAndLevels",
    "TestExternalPngLoadingAndFallback",
    "TestWorkerThreadConfigAndDrain",
    "AuditRecovery",
    "TestScriptDrivenModeAndDataSubsystems",
    "TestPausedScriptUi",
    "TestInterpreterTransientHeaps",
    "TestUiDeviceDetach",
    "TestDeviceLostAndRebindRecovery",
    "TestSceneActorTurnover",
    "TestDriverBoundaryAndLegacyIsolation",
    "TestC2202TrackedMemorySessionAndFaultInjection",
    "TestC2202SceneSyncJobsAndVfxIntegration",
    "TestC2202TwoPhaseScriptAndExtensionReload",
    "TestC2202MinimalRecoveryComparison",
    "TestC2203DiagnosticsIdentityAndExplicitEntry",
    "TestC2203PalLifecycleAndCameraSafeArea",
    "TestC11SafeHudReflow",
    "TestC2203ExplicitInputRoutingAndWindowStack",
    "TestC2203JointLocalePublishAndZeroScratchUi",
    "TestC2204ReadOnlyStageExtractAndVisibilitySeparation",
    "TestC2204RenderGraph7SlotAndBatchFramesCounterexamples",
    "TestC2204AssetLeasesCookedBundleAndFenceRetirement",
    "TestC2204Builtin4PipelinesAndProjectWarmupManifest",
    "TestC2204VfxEffectJsonViewportCullingAndDeviceRebuildFailure",
    "TestAuditP002InStepRestartPostUpdateRollback",
    "TestAuditP102UiActionRollbackAndExactOnceDelivery",
    "TestC2205EndToEndLifecycleProbeDeviceLossAndReentry",
    "TestC2205PartialStartupFailureReverseUnwindAndZeroLeaks",
    "TestTd015ExactWrittenRangeTracking",
    "TestTd014WholeFramePreflightAndNoDoubleUpload",
    "TestTd016TransactionalWindowStackOperations",
    "TestTd020PhysicalPassMergingAndBoundaries",
)
SUITE_PREFIX = "RUNTIME2D_SUITE "
REQUIRED_PROFILE = "RUNTIME2D_PROFILE dascript=ON ui=ON"
REQUIRED_ROLLBACK = "RUNTIME2D_ROLLBACK panic=boom_p0_02_audit level=1 score=15 recoveredScore=20"


def suite_evidence(log: str) -> list[str]:
    """Forward the actual in-process records from Node to the review log in order."""
    tags = ("RUNTIME2D_PROFILE", "RUNTIME2D_ROLLBACK", "RUNTIME2D_SUITE", "RUNTIME2D_SKIP", "RUNTIME2D_FAIL")
    return [line for line in log.splitlines() if line.lstrip().startswith(tags)]


def suite_names(stdout: str) -> list[str]:
    return [line[len(SUITE_PREFIX):] for line in stdout.splitlines() if line.startswith(SUITE_PREFIX)]


def check_suites(names: object, count: object, log: str) -> list[str]:
    """The historical gate is a lower bound. Verify what the binary actually ran."""
    if (not isinstance(names, list) or type(count) is not int or count != len(names)
            or any(not isinstance(s, str) or not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", s) for s in names)):
        return ["invalid Runtime2D in-process suite list or count"]
    if (len(set(names)) != len(names)
            or [s for s in names if s in REQUIRED_SUITES] != list(REQUIRED_SUITES)):
        return ["missing, duplicate or reordered Runtime2D in-process suite"]
    # The no-script build has a working level fallback, but never exercises panic recovery.
    expected = [REQUIRED_PROFILE]
    for name in names:
        if name == "TestP002TransactionalScriptAndLevels":
            expected.append(REQUIRED_ROLLBACK)
        expected.append(SUITE_PREFIX + name)
    if suite_evidence(log) != expected:
        return ["Runtime2D requires daScript and UI ON, successful panic recovery and matching suite records"]
    return []


CASES = {
    "nova_runtime_2d_input_transaction": (
        "C14 Runtime2D rollback, late input, pointer identity and Wave 10 input integration PASS"
    ),
    "nova_frame_probe_tests": "C23 PASS Runtime2D Probe CPU, synthetic delayed GPU, device replacement, teardown",
    "nova_runtime_spine_disabled_app_tests": "PASS P23 Spine Runtime2DApp (NullDevice)",
    "nova_live_property_tests": "PASS live tween: 160 siblings, 159 bindings, atomic failure/retry, sprites, no leaks",
    "nova_runtime_property_app_tests": "PASS script to presentation properties, pause, redraw, receipts, batch identity, zero leaks",
    "nova_initial_project_texture_tests": "PASS project texture and UI preloads, reset validation, rollback and device recovery",
    "nova_runtime_presentation_world_tests": "PASS presentation world replacement and rollback",
    "nova_material_override_tests": "PASS sprite tint: RGBA8 geometry, rejection/retry, alpha, capacity, isolation, no leaks",
    "nova_material_transaction_tests": "material transaction pass registry=1 package=0 heap=0",
    "nova_offscreen_retire_tests": (
        "PASS offscreen 64 groups, 256 full, 3 eviction refusals, 3 retry refusals, "
        "recovery, shutdown, zero leaks"
    ),
    "nova_catalog_texture_transaction_tests": (
        "PASS catalog upload rollback, retry, profile, live references, device rebind, "
        "3 x 64 replacements, explicit overrides, empty catalogs and zero leaks"
    ),
}
PREFIX = "RUNTIME2D_CASE "
FAIL = re.compile(r"(?im)^\s*(?:FAIL(?:URE|ED)?\b|Aborted\(|(?:Address|UndefinedBehavior)Sanitizer:)")


def log_line(row: dict) -> str:
    return PREFIX + json.dumps(row, ensure_ascii=True, sort_keys=True, separators=(",", ":"))


def _payloads(script: Path) -> dict[str, str]:
    out = {}
    for suffix in (".js", ".wasm"):
        path = script.with_suffix(suffix)
        with path.open("rb") as fp:
            start = fp.read(8)
            if not start or (suffix == ".wasm" and start != b"\0asm\x01\0\0\0"):
                raise ValueError(f"missing or invalid runtime test payload {path}")
            fp.seek(0)
            out[suffix[1:] + "Sha256"] = hashlib.file_digest(fp, "sha256").hexdigest()
    return out


def run_cases(build: Path, node: str, env: dict, run_checked) -> list[dict]:
    rows = []
    for name, marker in CASES.items():
        js = build / "bin" / f"{name}.js"
        before = _payloads(js)
        result = run_checked([node, str(js)], env=env, label=name)
        lines = result.stdout.rstrip("\r\n").splitlines()
        if (result.returncode != 0 or not lines or lines[-1] != marker or lines.count(marker) != 1
                or marker in result.stderr or FAIL.search(result.stdout) or FAIL.search(result.stderr)):
            raise ValueError(f"{name}: invalid execution evidence\n{result.stdout}\n{result.stderr}")
        if _payloads(js) != before:
            raise ValueError(f"{name}: test binary changed during execution")
        record = {"name": name, "exit": result.returncode, "summary": lines[-1], **before}
        print(log_line(record), flush=True)
        rows.append(record)
    return rows


def check_cases(rows: object, log: str) -> list[str]:
    if type(rows) is not list or len(rows) != len(CASES):
        return ["Runtime2D case inventory is incomplete or oversized"]
    lines = [line for line in log.splitlines() if line.startswith(PREFIX)]
    expected = []
    for row, (name, marker) in zip(rows, CASES.items(), strict=True):
        if (type(row) is not dict or set(row) != {"name", "summary", "exit", "jsSha256", "wasmSha256"}
                or row["name"] != name or row["summary"] != marker
                or type(row["exit"]) is not int or row["exit"] != 0
                or any(type(row[k]) is not str or not re.fullmatch("[0-9a-f]{64}", row[k])
                       for k in ("jsSha256", "wasmSha256"))):
            return [f"invalid or misplaced Runtime2D case {name}"]
        expected.append(log_line(row))
    if any(len({row[k] for row in rows}) != len(rows) for k in ("jsSha256", "wasmSha256")):
        return ["duplicate Runtime2D case binary"]
    if lines != expected:
        return ["Runtime2D case report differs from execution log"]
    return []
