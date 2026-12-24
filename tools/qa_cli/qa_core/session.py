"""QA-01 replay/parity, QA-02 locale+hot-reload+restart+archive, and QA-03 failure report/replay."""
from __future__ import annotations

from contextlib import contextmanager
import hashlib
import math
import os
from pathlib import Path
import stat
import sys
import tempfile
from typing import Any, Iterator

sys.dont_write_bytecode = True
os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")

from .runner import (
    build_toolchain_env,
    dumps_strict_json,
    ensure_outside_repo,
    invoke_qa_runner,
    loads_strict_json,
    validate_png_bytes,
)

_REPO_ROOT = Path(__file__).resolve().parents[3]
_GIT_ROOT = _REPO_ROOT.parent if (_REPO_ROOT.parent / ".git").exists() else _REPO_ROOT


def _ensure_outside_repo(path: Path, label: str = "output path") -> Path:
    return ensure_outside_repo(path, label)


def _is_reparse_or_symlink(path: Path) -> bool:
    try:
        info = path.lstat()
    except OSError:
        return False
    if stat.S_ISLNK(info.st_mode):
        return True
    file_attr_reparse = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x400)
    return bool(getattr(info, "st_file_attributes", 0) & file_attr_reparse)


def _contained_child(root: Path, *parts: str) -> Path:
    root_resolved = root.resolve()
    candidate = root_resolved
    for part in parts:
        if not part or "\x00" in part or part in (".", "..") or "/" in part or "\\" in part:
            raise ValueError(f"invalid relative path component: {part!r}")
        candidate = candidate / part
        if _is_reparse_or_symlink(candidate):
            raise ValueError(f"refusing symlink or reparse point inside {root_resolved}: {candidate}")
    resolved = candidate.resolve()
    if not resolved.is_relative_to(root_resolved):
        raise ValueError(f"path escapes {root_resolved}: {resolved}")
    return resolved


@contextmanager
def _isolated_work_dir(work_dir: Path | None, *, prefix: str) -> Iterator[Path]:
    if work_dir is None:
        with tempfile.TemporaryDirectory(prefix=prefix) as tmp_str:
            yield Path(tmp_str).resolve()
        return
    resolved = _ensure_outside_repo(work_dir, "work_dir")
    resolved.mkdir(parents=True, exist_ok=True)
    yield resolved

DIGEST_FIELDS = (
    "stateHash",
    "probeStateHash",
    "animDigest",
    "vfxDigest",
    "localeDigest",
    "score",
    "animMarkersConfirmed",
    "vfxAliveParticles",
)


def load_project_inputs(project_dir: Path) -> dict[str, Any]:
    """Read fixture project files so every CLI invocation exercises real authored files."""
    raw = os.fspath(project_dir)
    if not isinstance(raw, str) or not raw.strip() or "\x00" in raw:
        raise ValueError("project_dir must be a non-empty path without NUL bytes")
    project = Path(raw).resolve()
    cfg = loads_strict_json(_contained_child(project, "nova.project.json").read_text(encoding="utf-8"))
    replay_path = _contained_child(project, "inputs", "replay.json")
    replay_cfg = loads_strict_json(replay_path.read_text(encoding="utf-8"))
    events_spec = ",".join(f"{int(e['tick'])}:{e['action']}" for e in replay_cfg.get("events", []))
    return {
        "projectDir": str(project),
        "projectName": cfg.get("projectName", project.name),
        "buildIdentity": cfg.get("buildIdentity", "nova-m4-authoring-fixture-v1"),
        "seed": int(replay_cfg.get("seed", 42)),
        "ticks": int(replay_cfg.get("ticks", 24)),
        "locale": str(replay_cfg.get("locale", "en-US")),
        "inputsSpec": events_spec,
        "inputLogPath": str(replay_path),
        "replayJson": replay_cfg,
        "script": _contained_child(project, "scripts", "game.das").read_text(encoding="utf-8"),
        "upgradeScript": _contained_child(project, "scripts", "game_upgrade.das").read_text(encoding="utf-8"),
        "brokenScript": _contained_child(project, "scripts", "game_broken.das").read_text(encoding="utf-8"),
        "rml": _contained_child(project, "ui", "hud.rml").read_text(encoding="utf-8"),
        "rcss": _contained_child(project, "ui", "hud.rcss").read_text(encoding="utf-8"),
        "enCsv": _contained_child(project, "locales", "en-US.csv").read_text(encoding="utf-8"),
        "zhCsv": _contained_child(project, "locales", "zh-CN.csv").read_text(encoding="utf-8"),
        "brokenCsv": _contained_child(project, "locales", "zh-CN_broken.csv").read_text(encoding="utf-8"),
    }


def _common_runner_args(proj: dict[str, Any]) -> list[str]:
    return [
        "--seed", str(proj["seed"]),
        "--ticks", str(proj["ticks"]),
        "--inputs", proj["inputsSpec"],
        "--locale", proj["locale"],
        "--en-csv", proj["enCsv"],
        "--zh-csv", proj["zhCsv"],
        "--broken-csv", proj["brokenCsv"],
        "--script", proj["script"],
        "--upgrade-script", proj["upgradeScript"],
        "--broken-script", proj["brokenScript"],
        "--rml", proj["rml"],
        "--rcss", proj["rcss"],
        "--build-id", proj["buildIdentity"],
    ]


def _extract_digests(payload: dict[str, Any]) -> dict[str, Any]:
    return {k: payload.get(k) for k in DIGEST_FIELDS}


HARDWARE_GPU_SOURCES = frozenset({
    "gpu_vulkan",
    "gpu_webgl2",
    "gpu_metal",
    "gpu_d3d12",
    "gpu_gles3",
})

SOFTWARE_ADAPTER_TOKENS = (
    "swiftshader",
    "llvmpipe",
    "lavapipe",
    "software",
    "microsoft basic render",
    "warp",
)


def _capture_metadata(
    provider: str,
    *,
    source: str | None = None,
    gpu_readback: bool = False,
) -> dict[str, Any]:
    if provider == "gpu" and gpu_readback and source in HARDWARE_GPU_SOURCES:
        return {
            "captureSource": source,
            "gpuReadback": True,
        }
    # Headless/offscreen runners link no graphics backend. PNG encoding is independent of readback.
    return {
        "captureSource": "software_offscreen" if provider == "offscreen" else "none",
        "gpuReadback": False,
    }


def _is_software_adapter(adapter: Any) -> bool:
    if not isinstance(adapter, str) or not adapter.strip():
        return True
    lowered = adapter.lower()
    return any(tok in lowered for tok in SOFTWARE_ADAPTER_TOKENS)


def validate_gpu_capture_record(
    record: dict[str, Any],
    *,
    expected_session_id: int,
    expected_world_epoch: int,
    expected_device_epoch: int,
    expected_source: str | None = None,
    previous_frame_id: int = 0,
    out_png_path: Path | None = None,
    allowed_png_root: Path | None = None,
) -> tuple[bool, dict[str, Any]]:
    """Strictly verify a single PROBE-08 hardware GPU capture record against correlation and anti-spoof rules."""
    source = record.get("captureSource") or record.get("source")
    gpu_readback = record.get("gpuReadback")
    capture_status = record.get("captureStatus")
    adapter = record.get("adapter")

    # Negative 1: Software frame or spoofed provenance MUST be rejected.
    if (
        source not in HARDWARE_GPU_SOURCES
        or gpu_readback is not True
        or record.get("fabricatedPixels") is not False
        or capture_status != "captured_gpu"
        or _is_software_adapter(adapter)
        or (expected_source is not None and source != expected_source)
    ):
        return False, {
            "ok": False,
            "code": "UnsupportedPlatform",
            "error": "software_frame_rejected",
            "captureSource": source,
            "gpuReadback": bool(gpu_readback),
            "adapter": adapter,
        }

    # Negative 2: Stale or zero device epoch MUST be rejected.
    device_epoch = record.get("deviceEpoch")
    if (
        not isinstance(device_epoch, int)
        or isinstance(device_epoch, bool)
        or device_epoch <= 0
        or expected_device_epoch <= 0
        or device_epoch != expected_device_epoch
    ):
        return False, {
            "ok": False,
            "code": "DeviceLost",
            "error": "stale_device_epoch_rejected",
            "deviceEpoch": device_epoch,
            "expectedDeviceEpoch": expected_device_epoch,
        }

    # Negative 3: Cross-session or cross-match (worldEpoch) splicing MUST be rejected.
    session_id = record.get("sessionId")
    world_epoch = record.get("worldEpoch")
    if (
        not isinstance(session_id, int)
        or isinstance(session_id, bool)
        or not isinstance(world_epoch, int)
        or isinstance(world_epoch, bool)
        or session_id <= 0
        or world_epoch <= 0
        or session_id != expected_session_id
        or world_epoch != expected_world_epoch
    ):
        return False, {
            "ok": False,
            "code": "CrossContext",
            "error": "cross_session_splice_rejected",
            "sessionId": session_id,
            "expectedSessionId": expected_session_id,
            "worldEpoch": world_epoch,
            "expectedWorldEpoch": expected_world_epoch,
        }

    # Negative 4: Missing readback / missing or corrupted PNG MUST be rejected.
    pixels = record.get("pixels")
    if not isinstance(pixels, dict):
        return False, {
            "ok": False,
            "code": "UnsupportedPlatform",
            "error": "missing_gpu_readback_rejected",
        }
    png_hex = pixels.get("pngHex")
    png_path_raw = pixels.get("pngPath")
    png_bytes: bytes | None = None
    if isinstance(png_hex, str) and png_hex:
        try:
            png_bytes = bytes.fromhex(png_hex)
        except ValueError:
            return False, {
                "ok": False,
                "code": "InvalidArgument",
                "error": "missing_gpu_readback_rejected",
                "detail": "invalid pngHex",
            }
    elif isinstance(png_path_raw, str) and png_path_raw:
        if "\x00" in png_path_raw:
            return False, {
                "ok": False,
                "code": "InvalidArgument",
                "error": "missing_gpu_readback_rejected",
                "detail": "pngPath contains NUL byte",
            }
        raw_p = Path(png_path_raw)
        if ".." in raw_p.parts:
            return False, {
                "ok": False,
                "code": "InvalidArgument",
                "error": "missing_gpu_readback_rejected",
                "detail": "pngPath traversal rejected",
            }
        if allowed_png_root is not None:
            root = allowed_png_root.resolve()
            p = (raw_p if raw_p.is_absolute() else (root / raw_p))
            if _is_reparse_or_symlink(p):
                return False, {
                    "ok": False,
                    "code": "InvalidArgument",
                    "error": "missing_gpu_readback_rejected",
                    "detail": "pngPath symlink rejected",
                }
            resolved_p = p.resolve()
            if not resolved_p.is_relative_to(root):
                return False, {
                    "ok": False,
                    "code": "InvalidArgument",
                    "error": "missing_gpu_readback_rejected",
                    "detail": "pngPath escapes allowed root",
                }
            p = resolved_p
        else:
            if _is_reparse_or_symlink(raw_p):
                return False, {
                    "ok": False,
                    "code": "InvalidArgument",
                    "error": "missing_gpu_readback_rejected",
                    "detail": "pngPath symlink rejected",
                }
            p = raw_p.resolve()
        if not p.is_file():
            return False, {
                "ok": False,
                "code": "InvalidArgument",
                "error": "missing_gpu_readback_rejected",
                "detail": "pngPath not found",
            }
        png_bytes = p.read_bytes()
    if not png_bytes:
        return False, {
            "ok": False,
            "code": "UnsupportedPlatform",
            "error": "missing_gpu_readback_rejected",
        }
    try:
        png_info = validate_png_bytes(png_bytes)
    except ValueError as exc:
        return False, {
            "ok": False,
            "code": "InvalidArgument",
            "error": "missing_gpu_readback_rejected",
            "detail": str(exc),
        }

    claimed_sha = pixels.get("sha256") or record.get("pngSha256")
    if claimed_sha is not None and claimed_sha != png_info["sha256"]:
        return False, {
            "ok": False,
            "code": "VersionMismatch",
            "error": "png_sha256_mismatch",
            "claimedSha256": claimed_sha,
            "actualSha256": png_info["sha256"],
        }

    # Strict frameId / inputSeq / simTick / domVersion / DOM hit-box correlation.
    frame_id = record.get("gpuFrameId") if "gpuFrameId" in record else record.get("frameId")
    submitted_frame_id = record.get("submittedFrameId")
    sim_tick = record.get("simTick") if "simTick" in record else record.get("tick")
    input_seq = record.get("inputSeq")
    dom_version = record.get("domVersion")
    for field_name, val in (
        ("frameId", frame_id),
        ("submittedFrameId", submitted_frame_id),
        ("simTick", sim_tick),
        ("inputSeq", input_seq),
        ("domVersion", dom_version),
    ):
        if not isinstance(val, int) or isinstance(val, bool) or val < 0:
            return False, {
                "ok": False,
                "code": "VersionMismatch",
                "error": "correlation_field_invalid",
                "field": field_name,
            }
    if frame_id <= 0 or frame_id != submitted_frame_id or frame_id <= previous_frame_id or dom_version <= 0:
        return False, {
            "ok": False,
            "code": "VersionMismatch",
            "error": "gpu_frame_correlation_mismatch",
            "frameId": frame_id,
            "submittedFrameId": submitted_frame_id,
            "previousFrameId": previous_frame_id,
            "domVersion": dom_version,
        }

    snap = record.get("sceneSnapshot")
    if not isinstance(snap, dict):
        return False, {
            "ok": False,
            "code": "VersionMismatch",
            "error": "missing_scene_snapshot_correlation",
        }
    if (
        any(type(snap.get(k)) is not int for k in ("sessionId", "worldEpoch", "inputSeq", "domVersion"))
        or type(snap.get("simTick", snap.get("tick"))) is not int
        or snap.get("sessionId") != session_id
        or snap.get("worldEpoch") != world_epoch
        or snap.get("simTick", snap.get("tick")) != sim_tick
        or snap.get("inputSeq") != input_seq
        or snap.get("domVersion") != dom_version
        or ("stateHash" in record) != ("stateHash" in snap)
        or ("stateHash" in record and (not record["stateHash"] or snap["stateHash"] != record["stateHash"]))
        or any(k in snap and (type(snap[k]) is not int or snap[k] != frame_id)
               for k in ("frameId", "gpuFrameId", "submittedFrameId"))
        or ("deviceEpoch" in snap and (type(snap["deviceEpoch"]) is not int or snap["deviceEpoch"] != device_epoch))
    ):
        return False, {
            "ok": False,
            "code": "VersionMismatch",
            "error": "scene_snapshot_correlation_mismatch",
            "capture": {
                "sessionId": session_id,
                "worldEpoch": world_epoch,
                "simTick": sim_tick,
                "inputSeq": input_seq,
                "domVersion": dom_version,
            },
            "snapshot": snap,
        }

    hit_box = record.get("domHitBox")
    if not isinstance(hit_box, dict):
        return False, {
            "ok": False,
            "code": "VersionMismatch",
            "error": "missing_dom_hitbox",
        }
    rect = hit_box.get("rect")
    if (
        not isinstance(rect, list)
        or len(rect) != 4
        or not all(type(v) is int or (type(v) is float and math.isfinite(v)) for v in rect)
        or not all(0 <= v <= max(png_info["width"], png_info["height"]) for v in rect)
        or rect[2] <= 0
        or rect[3] <= 0
        or rect[0] < 0
        or rect[1] < 0
        or rect[0] + rect[2] > png_info["width"]
        or rect[1] + rect[3] > png_info["height"]
    ):
        return False, {
            "ok": False,
            "code": "VersionMismatch",
            "error": "invalid_dom_hitbox",
            "domHitBox": hit_box,
        }

    archived_path = None
    if out_png_path is not None:
        _ensure_outside_repo(out_png_path, "out_png_path")
        out_png_path.parent.mkdir(parents=True, exist_ok=True)
        out_png_path.write_bytes(png_bytes)
        archived_path = str(out_png_path.resolve())

    verified = {
        "ok": True,
        "sessionId": session_id,
        "worldEpoch": world_epoch,
        "deviceEpoch": device_epoch,
        "gpuFrameId": frame_id,
        "simTick": sim_tick,
        "inputSeq": input_seq,
        "domVersion": dom_version,
        "domHitBox": hit_box,
        "adapter": adapter,
        "captureProvider": "gpu",
        "captureStatus": "captured_gpu",
        "fabricatedPixels": False,
        **_capture_metadata("gpu", source=source, gpu_readback=True),
        "pixels": {
            **png_info,
            **({"path": archived_path} if archived_path else {}),
            **_capture_metadata("gpu", source=source, gpu_readback=True),
        },
    }
    return True, verified


def verify_gpu_capture_session(
    payload: dict[str, Any],
    *,
    out_dir: Path | None = None,
    expected_source: str | None = None,
    allowed_png_root: Path | None = None,
) -> tuple[int, dict[str, Any]]:
    """Verify a full PROBE-08 real-GPU capture session payload and optionally archive PNGs outside repo."""
    out_path = _ensure_outside_repo(out_dir, "out_dir") if out_dir is not None else None
    if out_path is not None:
        out_path.mkdir(parents=True, exist_ok=True)

    if payload.get("ok") is not True or type(payload.get("leaks")) is not int or payload["leaks"] != 0:
        return 2, {
            "ok": False,
            "code": "InvalidState",
            "error": "gpu_session_unhealthy_or_leaked",
            "leaks": payload.get("leaks"),
        }

    session_id = payload.get("sessionId")
    world_epoch = payload.get("worldEpoch")
    device_epoch = payload.get("deviceEpoch")
    source = payload.get("captureSource") or payload.get("source")
    if (
        not isinstance(session_id, int)
        or isinstance(session_id, bool)
        or session_id <= 0
        or not isinstance(world_epoch, int)
        or isinstance(world_epoch, bool)
        or world_epoch <= 0
        or not isinstance(device_epoch, int)
        or isinstance(device_epoch, bool)
        or device_epoch <= 0
    ):
        return 2, {
            "ok": False,
            "code": "InvalidArgument",
            "error": "invalid_gpu_session_envelope",
        }
    if source not in HARDWARE_GPU_SOURCES or (expected_source is not None and source != expected_source):
        return 2, {
            "ok": False,
            "code": "UnsupportedPlatform",
            "error": "software_frame_rejected",
            "captureSource": source,
        }

    captures = payload.get("captures")
    if not isinstance(captures, list) or not captures:
        return 2, {
            "ok": False,
            "code": "UnsupportedPlatform",
            "error": "missing_gpu_readback_rejected",
        }

    verified_captures: list[dict[str, Any]] = []
    prev_frame = 0
    for idx, rec in enumerate(captures, start=1):
        if not isinstance(rec, dict):
            return 2, {"ok": False, "code": "InvalidArgument", "error": "invalid_capture_entry"}
        png_dest = (out_path / f"gpu_frame_{idx:03d}.png") if out_path is not None else None
        ok, res = validate_gpu_capture_record(
            rec,
            expected_session_id=session_id,
            expected_world_epoch=world_epoch,
            expected_device_epoch=device_epoch,
            expected_source=source,
            previous_frame_id=prev_frame,
            out_png_path=png_dest,
            allowed_png_root=allowed_png_root,
        )
        if not ok:
            return 2, res
        prev_frame = res["gpuFrameId"]
        verified_captures.append(res)

    summary = {
        "ok": True,
        "mode": "verify-gpu-capture",
        "sessionId": session_id,
        "worldEpoch": world_epoch,
        "deviceEpoch": device_epoch,
        "adapter": verified_captures[0]["adapter"],
        "captureProvider": "gpu",
        "captureStatus": "captured_gpu",
        "fabricatedPixels": False,
        **_capture_metadata("gpu", source=source, gpu_readback=True),
        "captures": verified_captures,
        "leaks": 0,
    }
    if out_path is not None:
        (out_path / "gpu_capture_summary.json").write_text(
            dumps_strict_json(summary) + "\n", encoding="utf-8", newline="\n"
        )
    return 0, summary


def run_gpu_capture_verification(
    *,
    report_path: Path | None = None,
    runner_path: Path | None = None,
    runner_args: list[str] | None = None,
    out_dir: Path | None = None,
    expected_source: str | None = None,
) -> tuple[int, dict[str, Any]]:
    """Run a hardware GPU capture runner or load a GPU capture report and verify PROBE-08 invariants."""
    if report_path is not None:
        resolved_report = Path(report_path).resolve()
        payload = loads_strict_json(resolved_report.read_text(encoding="utf-8"))
        return verify_gpu_capture_session(
            payload,
            out_dir=out_dir,
            expected_source=expected_source,
            allowed_png_root=resolved_report.parent,
        )
    if runner_path is None:
        return 2, {"ok": False, "code": "InvalidArgument", "error": "report_or_runner_required"}
    with _isolated_work_dir(out_dir, prefix="nova_qa_gpu_") as work:
        env = build_toolchain_env(work)
        rc, payload, stderr = invoke_qa_runner(runner_path, list(runner_args or ()), cwd=work, env=env)
        if rc != 0:
            return rc, {
                "ok": False,
                "code": payload.get("code", "InternalError"),
                "error": payload.get("error", "gpu_runner_failed"),
                "payload": payload,
                "stderr": stderr.strip(),
            }
        return verify_gpu_capture_session(payload, out_dir=out_dir, expected_source=expected_source)


def capture_rejection(provider: str) -> dict[str, Any] | None:
    if provider in ("headless", "offscreen"):
        return None
    gpu = provider == "gpu"
    return {
        "ok": False,
        "code": "UnsupportedPlatform" if gpu else "InvalidArgument",
        "error": "gpu_readback_unavailable" if gpu else "unknown_capture_provider",
        "captureProvider": provider,
        "captureStatus": "unsupported_gpu" if gpu else "invalid_provider",
        "pixels": None,
        **_capture_metadata(provider),
    }


def _capture_conflict(provider: str, payload: dict[str, Any]) -> bool:
    # Older runners only emitted captureStatus. Never upgrade those results to GPU evidence.
    expected = _capture_metadata(provider)
    return (
        payload.get("gpuReadback", False) is not False
        or payload.get("captureSource", expected["captureSource"]) != expected["captureSource"]
        or payload.get("captureProvider", provider) != provider
        or (provider == "offscreen" and payload.get("captureStatus") != "captured_offscreen")
    )


def run_compile_check(
    *,
    project_dir: Path,
    runner_path: Path,
    script_override: Path | None = None,
    work_dir: Path | None = None,
) -> tuple[int, dict[str, Any]]:
    proj = load_project_inputs(project_dir)
    if script_override is not None:
        proj["script"] = script_override.read_text(encoding="utf-8")
    args = ["--mode", "compile-check", *_common_runner_args(proj)]
    with _isolated_work_dir(work_dir, prefix="nova_qa_cc_") as work:
        env = build_toolchain_env(work)
        rc, payload, stderr = invoke_qa_runner(runner_path, args, cwd=work, env=env)
    if stderr and "stderr" not in payload:
        payload["stderr"] = stderr.strip()
    return rc, payload


def run_deterministic_replay(
    *,
    project_dir: Path,
    native_runner: Path,
    wasm_runner: Path | None = None,
    repeats: int = 2,
    capture_provider: str = "headless",
    expected_hash: str | None = None,
    out_dir: Path | None = None,
) -> tuple[int, dict[str, Any]]:
    """Run QA-01 deterministic fixed-step replay across repeated runs and optional dual-target parity."""
    if rejection := capture_rejection(capture_provider):
        return 2, rejection
    if repeats < 1:
        raise ValueError("repeats must be >= 1")
    out_path = _ensure_outside_repo(out_dir, "out_dir") if out_dir is not None else None
    if out_path is not None:
        out_path.mkdir(parents=True, exist_ok=True)
    proj = load_project_inputs(project_dir)

    args = ["--mode", "replay", "--capture-provider", capture_provider, *_common_runner_args(proj)]
    if expected_hash:
        args.extend(["--expected-hash", expected_hash])

    with tempfile.TemporaryDirectory(prefix="nova_qa_replay_") as tmp_str:
        tmp_dir = Path(tmp_str).resolve()
        env = build_toolchain_env(tmp_dir)

        native_runs: list[dict[str, Any]] = []
        for _ in range(repeats):
            rc, payload, stderr = invoke_qa_runner(native_runner, args, cwd=tmp_dir, env=env)
            if rc != 0 or not payload.get("ok") or payload.get("leaks") != 0:
                return (rc if rc != 0 else 2), {
                    "ok": False,
                    "error": "native_replay_failed",
                    "payload": payload,
                    "stderr": stderr.strip(),
                }
            if _capture_conflict(capture_provider, payload):
                return 2, {"ok": False, "error": "capture_source_mismatch", "target": "native"}
            native_runs.append(payload)

        baseline = _extract_digests(native_runs[0])
        for idx, run_payload in enumerate(native_runs[1:], start=2):
            if _extract_digests(run_payload) != baseline:
                return 2, {
                    "ok": False,
                    "error": f"non_deterministic_native_repeat_{idx}",
                    "baseline": baseline,
                    "actual": _extract_digests(run_payload),
                }

        dual_target_parity = None
        wasm_digests = None
        if wasm_runner is not None:
            wrc, wpayload, wstderr = invoke_qa_runner(wasm_runner, args, cwd=tmp_dir, env=env)
            if wrc != 0 or not wpayload.get("ok") or wpayload.get("leaks") != 0:
                return (wrc if wrc != 0 else 2), {
                    "ok": False,
                    "error": "wasm_replay_failed",
                    "payload": wpayload,
                    "stderr": wstderr.strip(),
                }
            if _capture_conflict(capture_provider, wpayload):
                return 2, {"ok": False, "error": "capture_source_mismatch", "target": "wasm"}
            wasm_digests = _extract_digests(wpayload)
            dual_target_parity = (wasm_digests == baseline)
            if not dual_target_parity:
                return 2, {
                    "ok": False,
                    "error": "dual_target_parity_mismatch",
                    "native": baseline,
                    "wasm": wasm_digests,
                }

    # Validate capture contract honestly: headless MUST report unsupported_headless + pixels=null.
    first = native_runs[0]
    archived_png = None
    if capture_provider == "headless":
        if first.get("captureStatus") != "unsupported_headless" or first.get("pixels") is not None or first.get("fabricatedPixels"):
            return 2, {"ok": False, "error": "headless_fabricated_or_invalid_capture_status", "payload": first}
    elif capture_provider == "offscreen":
        px = first.get("pixels") or {}
        png_hex = px.get("pngHex")
        if not png_hex:
            return 2, {"ok": False, "error": "offscreen_missing_png", "payload": first}
        png_bytes = bytes.fromhex(png_hex)
        png_info = {**validate_png_bytes(png_bytes), **_capture_metadata(capture_provider)}
        if out_path is not None:
            png_path = out_path / "replay_capture.png"
            png_path.write_bytes(png_bytes)
            archived_png = {"path": str(png_path), **png_info}
        else:
            archived_png = png_info

    summary = {
        "ok": True,
        "mode": "replay",
        "buildIdentity": proj["buildIdentity"],
        "seed": proj["seed"],
        "ticks": proj["ticks"],
        "repeats": repeats,
        "repeatable": True,
        "dualTargetParity": dual_target_parity,
        "digests": baseline,
        "captureProvider": capture_provider,
        **_capture_metadata(capture_provider),
        "captureStatus": first.get("captureStatus"),
        "fabricatedPixels": False,
        "pixels": archived_png,
        "leaks": 0,
    }
    if out_path is not None:
        (out_path / "replay_summary.json").write_text(
            dumps_strict_json(summary) + "\n", encoding="utf-8", newline="\n"
        )
    return 0, summary


def run_qa02_session(
    *,
    project_dir: Path,
    runner_path: Path,
    out_dir: Path,
    capture_provider: str = "headless",
) -> tuple[int, dict[str, Any]]:
    """Run QA-02 gameplay session (locale switch, good & bad hot-reload, restart) and archive artifacts."""
    if rejection := capture_rejection(capture_provider):
        return 2, rejection
    out = _ensure_outside_repo(out_dir, "out_dir")
    out.mkdir(parents=True, exist_ok=True)
    proj = load_project_inputs(project_dir)

    args = ["--mode", "session-qa02", "--capture-provider", capture_provider, *_common_runner_args(proj)]
    with tempfile.TemporaryDirectory(prefix="nova_qa02_") as tmp_str:
        tmp_dir = Path(tmp_str).resolve()
        env = build_toolchain_env(tmp_dir)
        rc, payload, stderr = invoke_qa_runner(runner_path, args, cwd=tmp_dir, env=env)
    if rc != 0 or not payload.get("ok") or payload.get("leaks") != 0:
        return (rc if rc != 0 else 2), {"ok": False, "error": "qa02_session_failed", "payload": payload, "stderr": stderr}

    if _capture_conflict(capture_provider, payload):
        return 2, {"ok": False, "error": "capture_source_mismatch"}

    # Archive input transcript & deterministic state snapshots.
    transcript = {
        "schemaVersion": 1,
        "buildIdentity": proj["buildIdentity"],
        "seed": proj["seed"],
        "steps": [
            {"phase": "initial_en_us", "tick": 2, "action": "hit", "expectedScore": 10},
            {"phase": "locale_switch", "from": "en-US", "to": "zh-CN", "stalePointerRelease": "rejected"},
            {"phase": "good_hot_reload", "rule": "+10->+20", "newField": "combo=1", "tick": 4, "action": "hit", "expectedScore": 30},
            {"phase": "bad_hot_reload_rollback", "rule": "broken_script_and_hud_bind", "tick": 6, "action": "hit", "expectedScore": 50},
            {"phase": "clean_restart", "tickBeforeRestart": 6, "restoredLocale": "zh-CN"},
        ],
    }
    transcript_path = out / "input_transcript.json"
    transcript_path.write_text(dumps_strict_json(transcript) + "\n", encoding="utf-8", newline="\n")

    snapshots_path = out / "state_snapshots.json"
    snapshots_path.write_text(
        dumps_strict_json(payload.get("snapshots", [])) + "\n", encoding="utf-8", newline="\n"
    )

    archived_frames: list[dict[str, Any]] = []
    if capture_provider == "headless":
        if payload.get("captureStatus") != "unsupported_headless" or payload.get("pixels") is not None or payload.get("frames"):
            return 2, {"ok": False, "error": "headless_qa02_fabricated_pixels", "payload": payload}
    elif capture_provider == "offscreen":
        raw_frames = payload.get("frames", [])
        if len(raw_frames) < 2:
            return 2, {"ok": False, "error": "offscreen_expected_two_frames", "frameCount": len(raw_frames)}
        for idx, frame in enumerate(raw_frames, start=1):
            png_bytes = bytes.fromhex(frame["pngHex"])
            info = validate_png_bytes(png_bytes)
            frame_path = out / f"frame_{idx:03d}.png"
            frame_path.write_bytes(png_bytes)
            archived_frames.append({
                "frameId": frame["frameId"],
                "tick": frame["tick"],
                "path": str(frame_path),
                **info,
                **_capture_metadata(capture_provider),
            })
        if archived_frames[0]["sha256"] == archived_frames[1]["sha256"]:
            return 2, {"ok": False, "error": "offscreen_frames_identical_after_state_change"}
    else:
        return 2, {"ok": False, "error": f"unknown_capture_provider:{capture_provider}"}

    summary = {
        "ok": True,
        "mode": "session-qa02",
        "buildIdentity": proj["buildIdentity"],
        "seed": proj["seed"],
        "captureProvider": capture_provider,
        **_capture_metadata(capture_provider),
        "captureStatus": payload.get("captureStatus"),
        "fabricatedPixels": False,
        "pixels": None if capture_provider == "headless" else archived_frames,
        "localeSwitch": payload.get("localeSwitch"),
        "hotReloadGood": payload.get("hotReloadGood"),
        "hotReloadBad": payload.get("hotReloadBad"),
        "restartRoundtrip": payload.get("restartRoundtrip"),
        "archivedTranscript": str(transcript_path),
        "archivedSnapshots": str(snapshots_path),
        "archivedFrames": archived_frames,
        "leaks": payload.get("leaks", -1),
    }
    (out / "qa02_summary.json").write_text(
        dumps_strict_json(summary) + "\n", encoding="utf-8", newline="\n"
    )
    return 0, summary


def export_failure_report(
    *,
    project_dir: Path,
    runner_path: Path,
    scenario: str,
    report_path: Path,
    work_dir: Path | None = None,
) -> tuple[int, dict[str, Any]]:
    """Run QA-03 structured failure injection and export deterministic failure-report.json."""
    report_out = _ensure_outside_repo(report_path, "report_path")
    proj = load_project_inputs(project_dir)

    args = [
        "--mode", "inject-failure",
        "--scenario", scenario,
        "--capture-provider", "headless",
        *_common_runner_args(proj),
    ]
    with _isolated_work_dir(work_dir, prefix="nova_qa_fail_") as work:
        env = build_toolchain_env(work)
        rc, payload, stderr = invoke_qa_runner(runner_path, args, cwd=work, env=env)
    if rc == 0 or not payload.get("failureDetected") or payload.get("leaks") != 0:
        return 1, {
            "ok": False,
            "error": "expected_structured_failure_not_detected",
            "exitCode": rc,
            "payload": payload,
            "stderr": stderr,
        }
    if payload.get("captureStatus") != "unsupported_headless" or payload.get("pixels") is not None or payload.get("fabricatedPixels"):
        return 1, {
            "ok": False,
            "error": "headless_failure_report_fabricated_pixels",
            "payload": payload,
        }

    report_out.parent.mkdir(parents=True, exist_ok=True)
    report: dict[str, Any] = {
        "reportSchemaVersion": 1,
        "scenario": scenario,
        "buildIdentity": payload.get("buildIdentity", proj["buildIdentity"]),
        "module": payload.get("module"),
        "resourcePath": payload.get("resourcePath"),
        "line": payload.get("line"),
        "column": payload.get("column"),
        "tick": payload.get("tick"),
        "errorCode": payload.get("errorCode"),
        "message": payload.get("message"),
        "seed": proj["seed"],
        "ticks": proj["ticks"],
        "inputLogPath": proj["inputLogPath"],
        "projectDir": proj["projectDir"],
        "captureStatus": "unsupported_headless",
        "pixels": None,
        "fabricatedPixels": False,
        "leaks": payload.get("leaks", 0),
        "replayCommand": [
            "python", "-B", "tools/qa_cli/nova_qa.py", "replay",
            "--report", str(report_out),
            "--runner", str(Path(runner_path).resolve()),
            "--verify-reproduction",
        ],
    }
    for extra_key in ("oldSessionPlayable", "oldLocalePreserved", "expectedHash", "actualHash"):
        if extra_key in payload:
            report[extra_key] = payload[extra_key]

    canonical = dumps_strict_json(report) + "\n"
    report["reportDigestSha256"] = hashlib.sha256(canonical.encode("utf-8")).hexdigest()
    report_out.write_text(dumps_strict_json(report) + "\n", encoding="utf-8", newline="\n")
    return 0, report


def replay_from_failure_report(
    *,
    report_path: Path,
    runner_path: Path,
    work_dir: Path | None = None,
    verify_reproduction: bool = False,
) -> tuple[int, dict[str, Any]]:
    """Reproduce an exported QA-03 failure-report.json deterministically via nova_qa_runner."""
    report = loads_strict_json(report_path.read_text(encoding="utf-8"))
    project_dir = Path(report["projectDir"])
    proj = load_project_inputs(project_dir)
    proj["seed"] = int(report["seed"])
    proj["ticks"] = int(report.get("ticks", proj["ticks"]))

    scenario = report["scenario"]
    args = [
        "--mode", "inject-failure",
        "--scenario", scenario,
        "--capture-provider", "headless",
        *_common_runner_args(proj),
    ]
    with _isolated_work_dir(work_dir, prefix="nova_qa_rep_") as work:
        env = build_toolchain_env(work)
        rc, payload, stderr = invoke_qa_runner(runner_path, args, cwd=work, env=env)
    matched = (
        rc != 0
        and payload.get("failureDetected") is True
        and payload.get("module") == report.get("module")
        and payload.get("resourcePath") == report.get("resourcePath")
        and payload.get("line") == report.get("line")
        and payload.get("tick") == report.get("tick")
        and payload.get("errorCode") == report.get("errorCode")
        and payload.get("captureStatus") == "unsupported_headless"
        and payload.get("pixels") is None
        and payload.get("fabricatedPixels") is False
        and payload.get("leaks") == 0
    )
    result = {
        "ok": matched,
        "mode": "replay-from-report",
        "reportPath": str(report_path.resolve()),
        "scenario": scenario,
        "reproducedIdentically": matched,
        "module": payload.get("module"),
        "resourcePath": payload.get("resourcePath"),
        "line": payload.get("line"),
        "tick": payload.get("tick"),
        "errorCode": payload.get("errorCode"),
        "captureStatus": payload.get("captureStatus"),
        "pixels": payload.get("pixels"),
        "fabricatedPixels": payload.get("fabricatedPixels"),
        "leaks": payload.get("leaks"),
    }
    if stderr.strip():
        result["stderr"] = stderr.strip()
    if verify_reproduction:
        return (0 if matched else 2), result
    return (rc if rc != 0 else 2), result
