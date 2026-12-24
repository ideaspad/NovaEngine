"""C25 Developer Workflow: Incremental Watch Loop (`dev`) & VFX Preflight (`vfx-preflight`).

Zero external dependencies. Provides:
  - Polling-based file watcher across nova.project.json, scripts/, ui/, locales/, vfx/
    and required project assets, with fast mtime/size/SHA-256 diffing and per-domain
    incremental re-validation.
  - Schema-1 & Schema-2 VFX preflight validation + budget summary using host
    `nova_vfx_cook_cli` when available, with a deterministic pure-Python Schema-2
    emitter/cascade/cycle/budget analyzer fallback.
"""
from __future__ import annotations

from dataclasses import dataclass
import datetime
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
from typing import Any, Callable

sys.dont_write_bytecode = True

from .baker_bridge import BakerBridgeError, resolve_effect_compiler
from .crypto import sha256_hex
from .locale_graph import FIXED_LOCALES, resolve_locale_graph
from .path_safety import PathTraversalError, is_symlink_or_junction, safe_join
from .pipeline import (
    _check_dascript_syntax_and_entry,
    _check_locale_csv_diagnostics,
    _check_vfx_schema1_emitter,
    _find_json_key_line,
    _make_diagnostic,
    _reject_duplicate_json_keys,
    _reject_json_constant,
    _resolve_runtime2d_entry,
    run_project_check,
)

# ---------------------------------------------------------------------------
# Shared constants
# ---------------------------------------------------------------------------

WATCH_DOMAINS: tuple[str, ...] = ("manifest", "paths", "script", "ui", "locales", "vfx")
_WATCHED_DIRS: tuple[str, ...] = ("scripts", "ui", "locales", "vfx")
_SKIP_DIR_NAMES: frozenset[str] = frozenset({"__pycache__", ".git", ".hg", ".svn", "node_modules", "dist"})
_HASH_ALWAYS_MAX_BYTES = 2 * 1024 * 1024  # Hash small files directly to avoid coarse FS mtime collisions.
_UI_DIAG_CODES: frozenset[str] = frozenset({
    "missing_ui_rml",
    "invalid_ui_rml",
    "missing_ui_rcss",
    "invalid_ui_rcss",
    "unbalanced_rcss_braces",
    "missing_ui_themes_json",
    "malformed_ui_themes_json",
    "invalid_ui_themes_schema",
    "invalid_ui_theme_id",
    "duplicate_ui_theme_id",
    "invalid_ui_theme_token",
})
_UI_THEME_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")
_UI_HEX_COLOR_RE = re.compile(r"^#(?:[0-9A-Fa-f]{6}|[0-9A-Fa-f]{8})$")
_UI_THEME_TOKEN_KINDS: frozenset[str] = frozenset({"color", "spacing", "spacingPx", "fontScale", "font_scale"})

# NEF1 / Schema-2 protocol constants (mirroring engine/vfx/data/nef1_format.hpp)
_HEX16_LOWER_RE = re.compile(r"^[0-9a-f]{16}$")
_NEF1_MAX_SOURCE_BYTES = 256 * 1024
_NEF1_MAX_NODES = 16
_NEF1_MAX_BURSTS_PER_NODE = 8
_NEF1_MAX_CURVE_KEYS = 8
_NEF1_MAX_OUTPUTS_PER_NODE = 4
_NEF1_MAX_CASCADE_DEPTH = 2
_NEF1_MAX_PARENT_EVENTS_PER_STEP = 64
_NEF1_MAX_PARTICLES_HARD_CAP = 1_000_000
_NEF1_MAX_HISTORY_CAPACITY = 32_767
_NEF1_VALID_MODES = frozenset({"cpu_only", "auto", "force_gpu"})
_NEF1_VALID_RECOVERIES = frozenset({"restart", "continuous"})
_NEF1_VALID_SPACES = frozenset({"local", "world"})
_NEF1_VALID_OUTPUT_KINDS = frozenset({"quad", "trail"})
_NEF1_TIER_NAMES: tuple[str, ...] = ("high", "medium", "low", "minimal")
_NEF1_TIER_SCALES: tuple[float, ...] = (1.0, 0.75, 0.5, 0.25)


class DevWatchError(Exception):
    """Structured error for dev watch and VFX preflight CLI invocations."""

    def __init__(self, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.details = details or {}


# ---------------------------------------------------------------------------
# Pure-Python + native nef1_cook_cli VFX Preflight Analyzer
# ---------------------------------------------------------------------------

def _is_finite_number(value: Any) -> bool:
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return False
    return math.isfinite(float(value))


def _is_int_strict(value: Any) -> bool:
    return type(value) is int


def _resolve_optional_effect_compiler(explicit: Path | None, env: dict[str, str]) -> Path | None:
    """Resolve explicit or env-configured nova_vfx_cook_cli without failing if absent."""
    if explicit is not None:
        return resolve_effect_compiler(explicit, env)
    if env.get("NOVA_VFX_COOK_CLI", "").strip():
        return resolve_effect_compiler(None, env)
    discovered = shutil.which("nova_vfx_cook_cli", path=env.get("PATH", ""))
    if discovered:
        cand = Path(discovered)
        if cand.is_file() and not cand.is_symlink():
            return cand.resolve()
    return None


def _run_native_schema2_preflight(
    cli: Path,
    raw_bytes: bytes,
    rel_path: str,
    tier: int,
    env: dict[str, str],
) -> dict[str, Any]:
    """Run `nova_vfx_cook_cli preflight` on a Schema-2 effect file."""
    src_sha = sha256_hex(raw_bytes)
    try:
        with tempfile.TemporaryDirectory(prefix="nova-vfx-pf-") as tmp:
            work = Path(tmp)
            (work / "effect.json").write_bytes(raw_bytes)
            proc = subprocess.run(
                [str(cli), "preflight", "effect.json", "--tier", str(tier)],
                cwd=str(work),
                env=env,
                shell=False,
                stdin=subprocess.DEVNULL,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                timeout=30,
                check=False,
            )
    except (OSError, subprocess.TimeoutExpired) as exc:
        return {
            "path": rel_path,
            "schema": 2,
            "ok": False,
            "analyzer": "nef1_cook_cli",
            "sourceSha256": src_sha,
            "errors": [{
                "code": "vfx_preflight_tool_failed",
                "reason": "tool_execution_error",
                "emitterId": 0,
                "fieldPath": "/",
                "message": f"nova_vfx_cook_cli preflight failed: {exc}",
            }],
            "warnings": [],
        }

    out_txt = proc.stdout.decode("utf-8", errors="replace").strip()
    err_txt = proc.stderr.decode("utf-8", errors="replace").strip()
    if proc.returncode == 0:
        try:
            payload = json.loads(out_txt)
        except ValueError as exc:
            return {
                "path": rel_path,
                "schema": 2,
                "ok": False,
                "analyzer": "nef1_cook_cli",
                "sourceSha256": src_sha,
                "errors": [{
                    "code": "vfx_preflight_malformed_output",
                    "reason": "tool_output_error",
                    "emitterId": 0,
                    "fieldPath": "/",
                    "message": f"Malformed JSON from nova_vfx_cook_cli preflight: {exc}",
                }],
                "warnings": [],
            }
        payload["path"] = rel_path
        payload["schema"] = 2
        payload["analyzer"] = "nef1_cook_cli"
        payload.setdefault("errors", [])
        payload.setdefault("warnings", [])
        return payload

    # Native rejection: parse structured stderr diagnostic JSON if present.
    errors: list[dict[str, Any]] = []
    for line in err_txt.splitlines():
        line_s = line.strip()
        if not line_s:
            continue
        try:
            diag = json.loads(line_s)
            if isinstance(diag, dict):
                entry: dict[str, Any] = {
                    "code": str(diag.get("reason") or "vfx_preflight_rejected"),
                    "reason": str(diag.get("reason") or "vfx_preflight_rejected"),
                    "emitterId": int(diag.get("emitterId", 0)),
                    "fieldPath": str(diag.get("fieldPath") or "/"),
                    "message": str(diag.get("message") or line_s),
                }
                if "idChain" in diag and isinstance(diag["idChain"], list):
                    entry["idChain"] = diag["idChain"]
                if "byteOffset" in diag:
                    entry["byteOffset"] = diag["byteOffset"]
                errors.append(entry)
                continue
        except ValueError:
            pass
        errors.append({
            "code": "vfx_preflight_rejected",
            "reason": "vfx_preflight_rejected",
            "emitterId": 0,
            "fieldPath": "/",
            "message": line_s,
        })
    if not errors:
        errors.append({
            "code": "vfx_preflight_rejected",
            "reason": "vfx_preflight_rejected",
            "emitterId": 0,
            "fieldPath": "/",
            "message": f"nova_vfx_cook_cli preflight exited with code {proc.returncode}",
        })
    return {
        "path": rel_path,
        "schema": 2,
        "ok": False,
        "analyzer": "nef1_cook_cli",
        "sourceSha256": src_sha,
        "errors": errors,
        "warnings": [],
    }


def analyze_schema2_effect_python(
    raw_bytes: bytes,
    rel_path: str,
    *,
    tier: int = 0,
) -> dict[str, Any]:
    """Deterministic pure-Python Schema-2 VFX emitter/cascade/cycle/budget analyzer.

    Mirrors engine/vfx/data/nef1_compiler.cpp validation & PreflightEffectSourceJson
    so developers get exact diagnostics and budgets without needing a prior C++ build.
    """
    src_sha = sha256_hex(raw_bytes)
    errors: list[dict[str, Any]] = []
    warnings: list[dict[str, Any]] = []

    def add_err(
        code: str,
        message: str,
        *,
        field_path: str = "/",
        emitter_id: int = 0,
        line: int | None = None,
        column: int | None = None,
        id_chain: list[int] | None = None,
    ) -> None:
        item: dict[str, Any] = {
            "code": code,
            "reason": code,
            "emitterId": emitter_id,
            "fieldPath": field_path,
            "message": message,
        }
        if line is not None:
            item["line"] = line
        if column is not None:
            item["column"] = column
        if id_chain is not None:
            item["idChain"] = id_chain
        errors.append(item)

    def add_warn(code: str, message: str, *, field_path: str = "/", emitter_id: int = 0) -> None:
        warnings.append({
            "code": code,
            "emitterId": emitter_id,
            "fieldPath": field_path,
            "message": message,
        })

    if len(raw_bytes) > _NEF1_MAX_SOURCE_BYTES:
        add_err("source_too_large", f"Effect JSON exceeds 256 KiB limit ({len(raw_bytes)} bytes)")
        return {
            "path": rel_path,
            "schema": 2,
            "ok": False,
            "analyzer": "python_fallback",
            "sourceSha256": src_sha,
            "errors": errors,
            "warnings": warnings,
        }

    try:
        raw_text = raw_bytes.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        add_err("syntax_error", f"Effect JSON is not valid UTF-8: {exc}", line=1)
        return {
            "path": rel_path,
            "schema": 2,
            "ok": False,
            "analyzer": "python_fallback",
            "sourceSha256": src_sha,
            "errors": errors,
            "warnings": warnings,
        }

    try:
        doc = json.loads(
            raw_text,
            parse_constant=_reject_json_constant,
            object_pairs_hook=_reject_duplicate_json_keys,
        )
    except json.JSONDecodeError as exc:
        add_err("syntax_error", f"Malformed effect JSON: {exc.msg}", line=exc.lineno, column=exc.colno)
        return {
            "path": rel_path,
            "schema": 2,
            "ok": False,
            "analyzer": "python_fallback",
            "sourceSha256": src_sha,
            "errors": errors,
            "warnings": warnings,
        }
    except ValueError as exc:
        code = "duplicate_key" if "duplicate JSON key" in str(exc) else "syntax_error"
        add_err(code, str(exc), line=1)
        return {
            "path": rel_path,
            "schema": 2,
            "ok": False,
            "analyzer": "python_fallback",
            "sourceSha256": src_sha,
            "errors": errors,
            "warnings": warnings,
        }

    if not isinstance(doc, dict):
        add_err("syntax_error", "Effect JSON root must be an object", line=1)
        return {
            "path": rel_path,
            "schema": 2,
            "ok": False,
            "analyzer": "python_fallback",
            "sourceSha256": src_sha,
            "errors": errors,
            "warnings": warnings,
        }

    # Root fields
    if doc.get("schema") != 2:
        add_err(
            "invalid_schema_version",
            f"Expected schema=2, got {doc.get('schema')!r}",
            field_path="/schema",
            line=_find_json_key_line(raw_text, "schema") or 1,
        )
    guid = doc.get("assetGuid")
    if not isinstance(guid, str) or not _HEX16_LOWER_RE.fullmatch(guid) or guid == "0" * 16:
        add_err(
            "invalid_guid",
            f"assetGuid must be a non-zero 16-char lowercase hex string, got {guid!r}",
            field_path="/assetGuid",
            line=_find_json_key_line(raw_text, "assetGuid") or 1,
        )
    clock = doc.get("clock", "visual")
    if clock != "visual":
        add_err(
            "invalid_clock",
            f"clock must be 'visual', got {clock!r}",
            field_path="/clock",
            line=_find_json_key_line(raw_text, "clock") or 1,
        )
    step_hz = doc.get("stepHz", 60)
    if not _is_int_strict(step_hz) or not (1 <= step_hz <= 1000):
        add_err(
            "invalid_numeric_value",
            f"stepHz must be an integer in 1..1000, got {step_hz!r}",
            field_path="/stepHz",
            line=_find_json_key_line(raw_text, "stepHz") or 1,
        )
        step_hz = 60
    mode = doc.get("mode", "auto")
    if mode not in _NEF1_VALID_MODES:
        add_err(
            "invalid_mode",
            f"mode must be one of {sorted(_NEF1_VALID_MODES)}, got {mode!r}",
            field_path="/mode",
            line=_find_json_key_line(raw_text, "mode") or 1,
        )
        mode = "auto"
    recovery = doc.get("recovery", "continuous")
    if recovery not in _NEF1_VALID_RECOVERIES:
        add_err(
            "invalid_recovery",
            f"recovery must be one of {sorted(_NEF1_VALID_RECOVERIES)}, got {recovery!r}",
            field_path="/recovery",
            line=_find_json_key_line(raw_text, "recovery") or 1,
        )

    emitters = doc.get("emitters")
    if not isinstance(emitters, list) or not emitters:
        add_err(
            "missing_required_field",
            "emitters must be a non-empty array",
            field_path="/emitters",
            line=_find_json_key_line(raw_text, "emitters") or 1,
        )
        emitters = []
    elif len(emitters) > _NEF1_MAX_NODES:
        add_err(
            "budget_exceeded",
            f"emitters count {len(emitters)} exceeds NEF1 limit of {_NEF1_MAX_NODES}",
            field_path="/emitters",
            line=_find_json_key_line(raw_text, "emitters") or 1,
        )

    parsed_nodes: list[dict[str, Any]] = []
    nodes_by_id: dict[int, dict[str, Any]] = {}
    total_outputs = 0

    for idx, em in enumerate(emitters):
        em_path = f"/emitters/{idx}"
        if not isinstance(em, dict):
            add_err("syntax_error", f"emitters[{idx}] must be an object", field_path=em_path)
            continue
        eid = em.get("emitterId")
        if not _is_int_strict(eid) or eid <= 0 or eid > 0xFFFFFFFF:
            add_err(
                "invalid_numeric_value",
                f"emitters[{idx}].emitterId must be a positive uint32, got {eid!r}",
                field_path=f"{em_path}/emitterId",
                line=_find_json_key_line(raw_text, "emitterId") or 1,
            )
            continue
        if eid in nodes_by_id:
            add_err(
                "duplicate_emitter_id",
                f"Duplicate emitterId {eid}",
                field_path=f"{em_path}/emitterId",
                emitter_id=eid,
                line=_find_json_key_line(raw_text, "emitterId") or 1,
            )
            continue

        space = em.get("space")
        if space not in _NEF1_VALID_SPACES:
            add_err(
                "invalid_numeric_value",
                f"emitters[{idx}].space must be 'local' or 'world', got {space!r}",
                field_path=f"{em_path}/space",
                emitter_id=eid,
            )
        max_p = em.get("maxParticles")
        if not _is_int_strict(max_p) or not (1 <= max_p <= _NEF1_MAX_PARTICLES_HARD_CAP):
            add_err(
                "invalid_numeric_value",
                f"emitters[{idx}].maxParticles must be int in 1..{_NEF1_MAX_PARTICLES_HARD_CAP}, got {max_p!r}",
                field_path=f"{em_path}/maxParticles",
                emitter_id=eid,
            )
            max_p = 1
        lifetime = em.get("lifetime")
        if not (_is_finite_number(lifetime) and float(lifetime) > 0.0):
            add_err(
                "invalid_numeric_value",
                f"emitters[{idx}].lifetime must be a positive finite number, got {lifetime!r}",
                field_path=f"{em_path}/lifetime",
                emitter_id=eid,
            )
            lifetime_f = 1.0
        else:
            lifetime_f = float(lifetime)
            if lifetime_f * step_hz <= 1.0 + 1e-9:
                add_warn(
                    "short_lifetime_single_step",
                    "emitter lifetime resolves to <= 1 simulation step at configured stepHz",
                    field_path=f"{em_path}/lifetime",
                    emitter_id=eid,
                )

        if "size" in em:
            sz = em["size"]
            if not (isinstance(sz, list) and len(sz) == 2 and all(_is_finite_number(v) and float(v) > 0.0 for v in sz)):
                add_err(
                    "invalid_numeric_value",
                    f"emitters[{idx}].size must be [w, h] with positive finite numbers",
                    field_path=f"{em_path}/size",
                    emitter_id=eid,
                )

        has_speed_limit = "speedLimit" in em and em["speedLimit"] is not None
        if has_speed_limit:
            sl = em["speedLimit"]
            if not (_is_finite_number(sl) and float(sl) > 0.0):
                add_err(
                    "invalid_numeric_value",
                    f"emitters[{idx}].speedLimit must be a positive finite number",
                    field_path=f"{em_path}/speedLimit",
                    emitter_id=eid,
                )

        # Alpha curve validation
        if "alpha" in em:
            alpha = em["alpha"]
            if not isinstance(alpha, list) or not (2 <= len(alpha) <= _NEF1_MAX_CURVE_KEYS):
                add_err(
                    "curve_endpoint_invalid",
                    f"emitters[{idx}].alpha must contain 2..{_NEF1_MAX_CURVE_KEYS} [age, value] keys",
                    field_path=f"{em_path}/alpha",
                    emitter_id=eid,
                )
            else:
                prev_age: float | None = None
                for ki, pair in enumerate(alpha):
                    kpath = f"{em_path}/alpha/{ki}"
                    if not (isinstance(pair, list) and len(pair) == 2 and all(_is_finite_number(v) for v in pair)):
                        add_err("invalid_numeric_value", "alpha key must be [age, value]", field_path=kpath, emitter_id=eid)
                        continue
                    age_f, val_f = float(pair[0]), float(pair[1])
                    if not (0.0 <= val_f <= 1.0):
                        add_err("curve_value_out_of_range", "alpha key value must be in [0, 1]", field_path=kpath, emitter_id=eid)
                    if ki == 0 and age_f != 0.0:
                        add_err("curve_endpoint_invalid", "alpha curve first key age must be 0", field_path=kpath, emitter_id=eid)
                    if ki == len(alpha) - 1 and age_f != 1.0:
                        add_err("curve_endpoint_invalid", "alpha curve last key age must be 1", field_path=kpath, emitter_id=eid)
                    if prev_age is not None and not (age_f > prev_age):
                        add_err("curve_not_strictly_increasing", "alpha curve keys must be strictly increasing", field_path=kpath, emitter_id=eid)
                    prev_age = age_f

        # Exclusive bursts vs onDeath
        raw_bursts = em.get("bursts")
        has_bursts = isinstance(raw_bursts, list) and len(raw_bursts) > 0
        raw_on_death = em.get("onDeath")
        has_on_death = raw_on_death is not None
        if raw_bursts is not None and not isinstance(raw_bursts, list):
            add_err("syntax_error", "bursts must be an array", field_path=f"{em_path}/bursts", emitter_id=eid)
        if has_bursts == has_on_death:
            add_err(
                "module_dependency_order_violation",
                "emitter must declare either non-empty bursts or onDeath (exclusively)",
                field_path=em_path,
                emitter_id=eid,
            )

        if has_bursts:
            if len(raw_bursts) > _NEF1_MAX_BURSTS_PER_NODE:
                add_err(
                    "budget_exceeded",
                    f"bursts count {len(raw_bursts)} exceeds limit {_NEF1_MAX_BURSTS_PER_NODE}",
                    field_path=f"{em_path}/bursts",
                    emitter_id=eid,
                )
            total_burst_count = 0
            for bi, burst in enumerate(raw_bursts):
                bpath = f"{em_path}/bursts/{bi}"
                if not isinstance(burst, dict):
                    add_err("syntax_error", "burst entry must be an object", field_path=bpath, emitter_id=eid)
                    continue
                bt = burst.get("time")
                bc = burst.get("count")
                if not (_is_finite_number(bt) and float(bt) >= 0.0):
                    add_err("invalid_numeric_value", "burst.time must be >= 0", field_path=f"{bpath}/time", emitter_id=eid)
                if not _is_int_strict(bc) or bc < 1:
                    add_err("invalid_numeric_value", "burst.count must be a positive integer", field_path=f"{bpath}/count", emitter_id=eid)
                else:
                    total_burst_count += bc
                    if bc > max_p:
                        add_warn(
                            "burst_exceeds_max_particles",
                            f"single burst count ({bc}) exceeds maxParticles ({max_p}); excess spawns will drop",
                            field_path=f"{bpath}/count",
                            emitter_id=eid,
                        )
            if len(raw_bursts) > 1 and total_burst_count > max_p:
                add_warn(
                    "burst_exceeds_max_particles",
                    f"cumulative burst spawns ({total_burst_count}) exceed maxParticles ({max_p})",
                    field_path=f"{em_path}/bursts",
                    emitter_id=eid,
                )

        on_death_source: int | None = None
        on_death_count = 0
        if has_on_death:
            od_path = f"{em_path}/onDeath"
            if not isinstance(raw_on_death, dict):
                add_err("syntax_error", "onDeath must be an object", field_path=od_path, emitter_id=eid)
            else:
                src_id = raw_on_death.get("source")
                cnt = raw_on_death.get("count", 1)
                if not _is_int_strict(src_id) or src_id <= 0:
                    add_err("invalid_numeric_value", "onDeath.source must be a positive integer emitterId", field_path=f"{od_path}/source", emitter_id=eid)
                else:
                    on_death_source = src_id
                if not _is_int_strict(cnt) or cnt < 1 or cnt > 256:
                    add_err("invalid_numeric_value", "onDeath.count must be an integer in 1..256", field_path=f"{od_path}/count", emitter_id=eid)
                else:
                    on_death_count = cnt

        if has_speed_limit and not has_on_death:
            vel = em.get("velocity")
            vel_zero = not (isinstance(vel, list) and len(vel) == 2 and any(_is_finite_number(v) and float(v) != 0.0 for v in vel))
            if vel_zero:
                add_warn(
                    "unused_speed_limit_slack",
                    "speedLimit is set with zero velocity and no death inheritance; disables analytic GPU path",
                    field_path=f"{em_path}/speedLimit",
                    emitter_id=eid,
                )

        # Outputs validation
        outputs = em.get("outputs")
        node_history_points = 0
        has_trail = False
        if not isinstance(outputs, list) or not outputs:
            add_err("missing_required_field", "outputs must be a non-empty array", field_path=f"{em_path}/outputs", emitter_id=eid)
            outputs = []
        else:
            if len(outputs) > _NEF1_MAX_OUTPUTS_PER_NODE:
                add_err("budget_exceeded", f"outputs count {len(outputs)} exceeds limit {_NEF1_MAX_OUTPUTS_PER_NODE}", field_path=f"{em_path}/outputs", emitter_id=eid)
            if len(outputs) >= 3:
                add_warn(
                    "high_output_count_per_emitter",
                    "emitter declares >= 3 outputs; review overdraw and draw-call multiplier",
                    field_path=f"{em_path}/outputs",
                    emitter_id=eid,
                )
            seen_out_keys: set[tuple[str, int, str, str]] = set()
            for oidx, out_item in enumerate(outputs):
                opath = f"{em_path}/outputs/{oidx}"
                if not isinstance(out_item, dict):
                    add_err("syntax_error", "output entry must be an object", field_path=opath, emitter_id=eid)
                    continue
                okind = out_item.get("kind")
                order = out_item.get("order")
                mat = out_item.get("material")
                tex = out_item.get("texture")
                if okind not in _NEF1_VALID_OUTPUT_KINDS:
                    add_err("invalid_numeric_value", f"output kind must be 'quad' or 'trail', got {okind!r}", field_path=f"{opath}/kind", emitter_id=eid)
                if not _is_int_strict(order):
                    add_err("invalid_numeric_value", "output order must be an integer", field_path=f"{opath}/order", emitter_id=eid)
                if not isinstance(mat, str) or not _HEX16_LOWER_RE.fullmatch(mat) or mat == "0" * 16:
                    add_err("invalid_guid", f"material GUID must be non-zero 16-char lowercase hex, got {mat!r}", field_path=f"{opath}/material", emitter_id=eid)
                if not isinstance(tex, str) or not _HEX16_LOWER_RE.fullmatch(tex) or tex == "0" * 16:
                    add_err("invalid_guid", f"texture GUID must be non-zero 16-char lowercase hex, got {tex!r}", field_path=f"{opath}/texture", emitter_id=eid)
                if isinstance(mat, str) and isinstance(tex, str) and mat == tex:
                    add_err("output_texture_kind_mismatch", "output material and texture GUID cannot be identical", field_path=f"{opath}/texture", emitter_id=eid)

                hist = out_item.get("history")
                if okind == "trail":
                    has_trail = True
                    if not isinstance(hist, dict):
                        add_err("output_history_invalid", "trail output requires a 'history' object", field_path=opath, emitter_id=eid)
                    else:
                        cap = hist.get("capacity")
                        sp = hist.get("spacing")
                        hl = hist.get("lifetime")
                        hw = hist.get("width")
                        if not _is_int_strict(cap) or not (2 <= cap <= _NEF1_MAX_HISTORY_CAPACITY):
                            add_err("output_history_invalid", f"history.capacity must be in 2..{_NEF1_MAX_HISTORY_CAPACITY}", field_path=f"{opath}/history/capacity", emitter_id=eid)
                        else:
                            node_history_points += max_p * cap
                        if not (_is_finite_number(sp) and float(sp) >= 0.0):
                            add_err("output_history_invalid", "history.spacing must be >= 0", field_path=f"{opath}/history/spacing", emitter_id=eid)
                        if not (_is_finite_number(hl) and float(hl) > 0.0):
                            add_err("output_history_invalid", "history.lifetime must be > 0", field_path=f"{opath}/history/lifetime", emitter_id=eid)
                        if not (_is_finite_number(hw) and float(hw) > 0.0):
                            add_err("output_history_invalid", "history.width must be > 0", field_path=f"{opath}/history/width", emitter_id=eid)
                elif okind == "quad" and hist is not None:
                    add_err("output_history_invalid", "quad output forbids 'history'", field_path=f"{opath}/history", emitter_id=eid)

                if isinstance(okind, str) and _is_int_strict(order) and isinstance(mat, str) and isinstance(tex, str):
                    okey = (okind, order, mat, tex)
                    if okey in seen_out_keys:
                        add_err("output_duplicate", "duplicate output on emitter", field_path=opath, emitter_id=eid)
                    seen_out_keys.add(okey)
                total_outputs += 1

        node_rec = {
            "index": idx,
            "emitterId": eid,
            "maxParticles": max_p,
            "hasSpeedLimit": has_speed_limit,
            "hasOnDeath": has_on_death,
            "onDeathSource": on_death_source,
            "onDeathCount": on_death_count,
            "hasTrail": has_trail,
            "historyPoints": node_history_points,
            "outputCount": len(outputs),
        }
        parsed_nodes.append(node_rec)
        nodes_by_id[eid] = node_rec

    # Dependency graph validation: missing parent, self-reference, cycles, cascade depth <= 2
    death_edges: list[tuple[int, int, int]] = []  # (parent_id, child_id, spawn_count)
    for node in parsed_nodes:
        eid = node["emitterId"]
        src = node["onDeathSource"]
        if src is None:
            continue
        em_path = f"/emitters/{node['index']}/onDeath/source"
        if src == eid:
            add_err(
                "self_reference",
                f"emitterId {eid} cannot reference itself in onDeath.source",
                field_path=em_path,
                emitter_id=eid,
                id_chain=[eid, eid],
            )
            continue
        if src not in nodes_by_id:
            add_err(
                "missing_parent_emitter",
                f"emitterId {eid} onDeath.source={src} does not match any emitterId in this effect",
                field_path=em_path,
                emitter_id=eid,
            )
            continue
        death_edges.append((src, eid, node["onDeathCount"]))

    # Walk parent chains to detect cycles and compute cascade depth deterministically.
    reported_cycles: set[tuple[int, ...]] = set()
    max_cascade_depth = 0
    for node in sorted(parsed_nodes, key=lambda n: n["emitterId"]):
        eid = node["emitterId"]
        chain: list[int] = [eid]
        seen_pos: dict[int, int] = {eid: 0}
        cur = node
        while cur["onDeathSource"] is not None:
            parent_id = cur["onDeathSource"]
            if parent_id == cur["emitterId"] or parent_id not in nodes_by_id:
                break
            if parent_id in seen_pos:
                cycle_slice = chain[seen_pos[parent_id]:] + [parent_id]
                # Normalize cycle key by rotating smallest ID first so each cycle is reported once.
                ring = cycle_slice[:-1]
                min_i = ring.index(min(ring))
                canon = tuple(ring[min_i:] + ring[:min_i])
                if canon not in reported_cycles:
                    reported_cycles.add(canon)
                    add_err(
                        "dependency_cycle",
                        f"onDeath dependency cycle detected: {' -> '.join(str(x) for x in cycle_slice)}",
                        field_path=f"/emitters/{node['index']}/onDeath/source",
                        emitter_id=eid,
                        id_chain=cycle_slice,
                    )
                break
            seen_pos[parent_id] = len(chain)
            chain.append(parent_id)
            cur = nodes_by_id[parent_id]
        else:
            depth = len(chain) - 1
            if depth > max_cascade_depth:
                max_cascade_depth = depth
            if depth > _NEF1_MAX_CASCADE_DEPTH:
                add_err(
                    "cascade_depth_exceeded",
                    f"emitterId {eid} cascade depth {depth} exceeds NEF1 limit {_NEF1_MAX_CASCADE_DEPTH} "
                    f"(chain: {' <- '.join(str(x) for x in chain)})",
                    field_path=f"/emitters/{node['index']}/onDeath/source",
                    emitter_id=eid,
                    id_chain=list(reversed(chain)),
                )

    if errors:
        return {
            "path": rel_path,
            "schema": 2,
            "ok": False,
            "analyzer": "python_fallback",
            "assetGuid": guid if isinstance(guid, str) else "",
            "sourceSha256": src_sha,
            "stepHz": step_hz,
            "mode": mode,
            "qualityTier": _NEF1_TIER_NAMES[min(max(tier, 0), 3)],
            "emitterCount": len(parsed_nodes),
            "outputCount": total_outputs,
            "deathEdgeCount": len(death_edges),
            "maxCascadeDepth": max_cascade_depth,
            "errors": errors,
            "warnings": warnings,
        }

    # Partition emitters into connected dependency groups (undirected components over onDeath edges).
    adj: dict[int, set[int]] = {n["emitterId"]: set() for n in parsed_nodes}
    children_of: dict[int, list[tuple[int, int]]] = {n["emitterId"]: [] for n in parsed_nodes}
    for parent_id, child_id, spawn_cnt in death_edges:
        adj[parent_id].add(child_id)
        adj[child_id].add(parent_id)
        children_of[parent_id].append((child_id, spawn_cnt))

    visited_ids: set[int] = set()
    raw_groups: list[list[int]] = []
    for eid in sorted(nodes_by_id):
        if eid in visited_ids:
            continue
        comp: list[int] = []
        stack = [eid]
        while stack:
            cur_id = stack.pop()
            if cur_id in visited_ids:
                continue
            visited_ids.add(cur_id)
            comp.append(cur_id)
            for nxt in sorted(adj[cur_id]):
                if nxt not in visited_ids:
                    stack.append(nxt)
        comp.sort()
        raw_groups.append(comp)
    raw_groups.sort(key=lambda g: g[0])

    # Compute deterministic per-group and effect-wide budget estimates.
    groups_out: list[dict[str, Any]] = []
    tot_slots = 0
    tot_hist = 0
    tot_pevents = 0
    tot_cascade = 0
    tot_cpu_b = 0
    tot_ana_b = 0
    tot_cmp_b = 0

    for g_row, member_ids in enumerate(raw_groups):
        g_nodes = [nodes_by_id[m] for m in member_ids]
        g_slots = sum(n["maxParticles"] for n in g_nodes)
        g_hist = sum(n["historyPoints"] for n in g_nodes)
        g_pevents = 0
        g_cascade = 0
        for n in g_nodes:
            ch = children_of[n["emitterId"]]
            if ch:
                ev_cap = min(n["maxParticles"], _NEF1_MAX_PARENT_EVENTS_PER_STEP)
                g_pevents += ev_cap
                for _cid, cnt in ch:
                    g_cascade += ev_cap * cnt

        analytic_ok = not any(n["hasSpeedLimit"] or n["hasOnDeath"] or n["hasTrail"] for n in g_nodes)
        sem_candidates = ["cpu"]
        if analytic_ok:
            sem_candidates.append("analytic")
        sem_candidates.append("compute")

        if not analytic_ok:
            add_warn(
                "analytic_excluded_by_feature",
                "dependency group excluded from analytic GPU path by speedLimit, onDeath, or trail",
                field_path="/emitters",
                emitter_id=member_ids[0],
            )

        g_cpu_b = g_slots * 64 + g_hist * 24 + g_pevents * 32
        g_ana_b = (g_slots * 32) if analytic_ok else 0
        g_cmp_b = g_slots * 48 + g_hist * 24 + g_pevents * 32

        tot_slots += g_slots
        tot_hist += g_hist
        tot_pevents += g_pevents
        tot_cascade += g_cascade
        tot_cpu_b += g_cpu_b
        tot_ana_b += g_ana_b
        tot_cmp_b += g_cmp_b

        groups_out.append({
            "groupRow": g_row,
            "minEmitterId": member_ids[0],
            "memberEmitterIds": member_ids,
            "nodeCount": len(member_ids),
            "maxLiveSlots": g_slots,
            "maxHistoryPoints": g_hist,
            "maxParentEventsPerStep": g_pevents,
            "maxCascadeBirthRequestsPerStep": g_cascade,
            "semanticCandidates": sem_candidates,
            "peakCpuBytes": g_cpu_b,
            "peakAnalyticBytes": g_ana_b,
            "peakComputeBytes": g_cmp_b,
        })

    if tot_slots > 4096:
        add_warn("high_live_slot_count", "total maxLiveSlots exceeds 4096 advisory threshold", field_path="/emitters")
    if tot_hist > 4096 or tot_cpu_b > 1024 * 1024:
        add_warn("large_history_footprint", "estimated peak CPU memory or trail history exceeds 1 MiB / 4096-point advisory", field_path="/emitters")
    if tot_cascade > 64:
        add_warn("cascade_amplification_high", "cascade birth requests per step exceed 64 advisory threshold", field_path="/emitters")

    tier_recs: list[dict[str, Any]] = []
    for t_idx, (t_name, scale) in enumerate(zip(_NEF1_TIER_NAMES, _NEF1_TIER_SCALES)):
        scaled_slots = max(len(parsed_nodes), int(math.ceil(tot_slots * scale))) if tot_slots > 0 else 0
        scaled_hist = int(math.ceil(tot_hist * scale)) if tot_hist > 0 else 0
        g_paths: list[str] = []
        for g in groups_out:
            cands = g["semanticCandidates"]
            if mode == "cpu_only":
                g_paths.append("cpu")
            elif mode == "force_gpu":
                g_paths.append("analytic" if "analytic" in cands else "compute")
            else:
                if "analytic" in cands:
                    g_paths.append("analytic")
                elif t_idx <= 1 and "compute" in cands:
                    g_paths.append("compute")
                else:
                    g_paths.append("cpu")
        tier_recs.append({
            "tier": t_name,
            "scaledLiveSlots": scaled_slots,
            "scaledHistoryPoints": scaled_hist,
            "estimatedCpuBytes": int(math.ceil(tot_cpu_b * scale)),
            "estimatedAnalyticBytes": int(math.ceil(tot_ana_b * scale)),
            "estimatedComputeBytes": int(math.ceil(tot_cmp_b * scale)),
            "allGroupsSatisfied": True,
            "groupPaths": g_paths,
        })

    return {
        "path": rel_path,
        "schema": 2,
        "ok": True,
        "analyzer": "python_fallback",
        "assetGuid": guid,
        "sourceSha256": src_sha,
        "stepHz": step_hz,
        "mode": mode,
        "qualityTier": _NEF1_TIER_NAMES[min(max(tier, 0), 3)],
        "emitterCount": len(parsed_nodes),
        "groupCount": len(groups_out),
        "outputCount": total_outputs,
        "deathEdgeCount": len(death_edges),
        "maxCascadeDepth": max_cascade_depth,
        "totals": {
            "maxLiveSlots": tot_slots,
            "maxHistoryPoints": tot_hist,
            "maxParentEventsPerStep": tot_pevents,
            "maxCascadeBirthRequestsPerStep": tot_cascade,
        },
        "estimatedPeakMemoryBytes": {
            "cpu": tot_cpu_b,
            "analytic": tot_ana_b,
            "compute": tot_cmp_b,
        },
        "groups": groups_out,
        "recommendedPathsByTier": tier_recs,
        "warnings": warnings,
        "errors": [],
    }


def _analyze_schema1_effect(
    raw_bytes: bytes,
    rel_path: str,
    *,
    atlas_obj: dict[str, Any] | None,
    effect_compiler: Path | None,
    env: dict[str, str],
) -> dict[str, Any]:
    """Validate a Schema-1 single emitter JSON and return a normalized budget report."""
    src_sha = sha256_hex(raw_bytes)
    diags = _check_vfx_schema1_emitter(rel_path, raw_bytes, atlas_obj, effect_compiler, env)
    used_native = effect_compiler is not None and not diags
    analyzer = "nef1_cook_cli" if used_native else "python_fallback"

    errors = [
        {
            "code": d["code"],
            "reason": d["code"],
            "emitterId": 0,
            "fieldPath": "/",
            "line": d.get("line"),
            "column": d.get("column"),
            "message": d["message"],
        }
        for d in diags if d["severity"] == "error"
    ]
    warnings = [
        {
            "code": d["code"],
            "emitterId": 0,
            "fieldPath": "/",
            "message": d["message"],
        }
        for d in diags if d["severity"] == "warning"
    ]

    max_p = 0
    out_cnt = 1
    try:
        obj = json.loads(raw_bytes.decode("utf-8-sig"))
        if isinstance(obj, dict):
            if _is_int_strict(obj.get("maxParticles")) and obj["maxParticles"] > 0:
                max_p = obj["maxParticles"]
            if isinstance(obj.get("outputs"), list) and obj["outputs"]:
                out_cnt = len(obj["outputs"])
    except (UnicodeDecodeError, ValueError):
        pass

    cpu_bytes = max_p * 64
    return {
        "path": rel_path,
        "schema": 1,
        "ok": len(errors) == 0,
        "analyzer": analyzer,
        "sourceSha256": src_sha,
        "emitterCount": 1 if not errors else 0,
        "groupCount": 1 if not errors else 0,
        "outputCount": out_cnt if not errors else 0,
        "deathEdgeCount": 0,
        "maxCascadeDepth": 0,
        "totals": {
            "maxLiveSlots": max_p,
            "maxHistoryPoints": 0,
            "maxParentEventsPerStep": 0,
            "maxCascadeBirthRequestsPerStep": 0,
        },
        "estimatedPeakMemoryBytes": {
            "cpu": cpu_bytes,
            "analytic": 0,
            "compute": 0,
        },
        "warnings": warnings,
        "errors": errors,
    }


def _detect_effect_schema(raw_bytes: bytes, rel_path: str) -> int:
    try:
        obj = json.loads(raw_bytes.decode("utf-8-sig"))
        if isinstance(obj, dict):
            if obj.get("schema") == 2 or "emitters" in obj:
                return 2
            if obj.get("schema") == 1 or "lifetimeMin" in obj or "lifetimeMax" in obj:
                return 1
    except (UnicodeDecodeError, ValueError):
        pass
    return 2 if rel_path.lower().endswith(".effect.json") else 1


def _discover_project_effects(
    project_dir: Path,
) -> tuple[list[tuple[str, Path, int | None]], dict[str, Any] | None]:
    """Discover all Schema-1 and Schema-2 VFX files inside a NovaEngine project."""
    root = project_dir.resolve()
    cfg_path = root / "nova.project.json"
    project_cfg: dict[str, Any] = {}
    if cfg_path.is_file() and not cfg_path.is_symlink():
        try:
            loaded = json.loads(cfg_path.read_text(encoding="utf-8"))
            if isinstance(loaded, dict):
                project_cfg = loaded
        except (OSError, ValueError):
            pass

    r2d = project_cfg.get("runtime2d") if isinstance(project_cfg.get("runtime2d"), dict) else {}
    atlas_obj: dict[str, Any] | None = None
    atlas_rel = r2d.get("atlasManifestJson")
    if isinstance(atlas_rel, str) and atlas_rel.strip():
        try:
            ap = safe_join(root, atlas_rel, label="atlasManifestJson")
            if ap.is_file():
                loaded_atlas = json.loads(ap.read_text(encoding="utf-8-sig"))
                if isinstance(loaded_atlas, dict):
                    atlas_obj = loaded_atlas
        except (PathTraversalError, OSError, ValueError):
            pass

    discovered: list[tuple[str, Path, int | None]] = []
    seen: set[str] = set()

    def _add(rel: str, forced_schema: int | None) -> None:
        norm = rel.replace("\\", "/")
        if norm in seen:
            return
        try:
            disk = safe_join(root, norm, label="vfx effect path")
        except PathTraversalError:
            return
        if disk.is_symlink():
            return
        seen.add(norm)
        discovered.append((norm, disk, forced_schema))

    # 1. Explicit Schema-1 vfxJson
    vfx_rel = project_cfg.get("vfxJson", r2d.get("vfxJson"))
    if isinstance(vfx_rel, str) and vfx_rel.strip():
        _add(vfx_rel.strip(), 1)

    # 2. presentationCatalog Effect assets
    pres_cat = project_cfg.get("presentationCatalog")
    if isinstance(pres_cat, dict) and isinstance(pres_cat.get("assets"), list):
        for item in pres_cat["assets"]:
            if isinstance(item, dict) and item.get("kind") == "Effect" and isinstance(item.get("path"), str):
                _add(item["path"], 2)

    # 3. *.effect.json in requiredProjectFiles
    req_files = project_cfg.get("requiredProjectFiles")
    if isinstance(req_files, list):
        for rel in req_files:
            if isinstance(rel, str) and rel.lower().endswith(".effect.json"):
                _add(rel, 2)

    # 4. Scan vfx/ directory for any additional *.effect.json or *.json files
    vfx_dir = root / "vfx"
    if vfx_dir.is_dir() and not vfx_dir.is_symlink():
        for p in sorted(vfx_dir.rglob("*.json")):
            if not p.is_file() or p.is_symlink():
                continue
            rel = p.relative_to(root).as_posix()
            forced = 2 if rel.lower().endswith(".effect.json") else None
            _add(rel, forced)

    discovered.sort(key=lambda item: item[0])
    return discovered, atlas_obj


def run_vfx_preflight(
    project_dir: Path | None = None,
    *,
    effect_path: Path | None = None,
    tier: int = 0,
    effect_compiler: Path | None = None,
    env: dict[str, str] | None = None,
) -> dict[str, Any]:
    """Run Schema-1/Schema-2 VFX validation + budget summary across a project or single effect."""
    if project_dir is None and effect_path is None:
        raise DevWatchError("missing_target", "Specify --project <dir> and/or --effect <path>")
    if not _is_int_strict(tier) or not (0 <= tier <= 3):
        raise DevWatchError("invalid_tier", f"--tier must be an integer in 0..3, got {tier!r}")

    active_env = dict(os.environ if env is None else env)
    try:
        resolved_cli = _resolve_optional_effect_compiler(effect_compiler, active_env)
    except BakerBridgeError as exc:
        raise DevWatchError(exc.code, exc.message, exc.details) from exc

    resolved_project: Path | None = None
    atlas_obj: dict[str, Any] | None = None
    targets: list[tuple[str, Path, int | None]] = []

    if project_dir is not None:
        p_raw = Path(project_dir)
        if not p_raw.is_dir():
            raise DevWatchError("missing_project_dir", f"Project directory not found: {p_raw}")
        resolved_project = p_raw.resolve()

    if effect_path is not None:
        e_raw = Path(effect_path)
        if e_raw.is_absolute():
            disk = e_raw.resolve()
            if resolved_project is not None:
                try:
                    rel_label = disk.relative_to(resolved_project).as_posix()
                except ValueError:
                    rel_label = disk.as_posix()
            else:
                rel_label = disk.name
        elif resolved_project is not None:
            try:
                disk = safe_join(resolved_project, e_raw.as_posix(), label="effect path")
            except PathTraversalError as exc:
                raise DevWatchError("path_traversal_rejected", str(exc)) from exc
            rel_label = disk.relative_to(resolved_project).as_posix()
        else:
            disk = e_raw.resolve()
            rel_label = e_raw.as_posix()
        if disk.is_symlink() or not disk.is_file():
            raise DevWatchError("missing_effect_file", f"VFX effect file not found: {effect_path}")
        if resolved_project is not None:
            _, atlas_obj = _discover_project_effects(resolved_project)
        targets.append((rel_label, disk, None))
    elif resolved_project is not None:
        targets, atlas_obj = _discover_project_effects(resolved_project)

    effects_out: list[dict[str, Any]] = []
    analyzers_used: set[str] = set()
    total_emitters = 0
    total_groups = 0
    total_outputs = 0
    total_edges = 0
    total_slots = 0
    total_hist = 0
    total_pevents = 0
    total_cascade = 0
    total_cpu_b = 0
    total_ana_b = 0
    total_cmp_b = 0
    total_errors = 0
    total_warnings = 0

    for rel, disk, forced_schema in targets:
        if not disk.is_file():
            res = {
                "path": rel,
                "schema": forced_schema or 2,
                "ok": False,
                "analyzer": "python_fallback",
                "errors": [{
                    "code": "missing_effect_file",
                    "reason": "missing_effect_file",
                    "emitterId": 0,
                    "fieldPath": "/",
                    "message": f"Declared VFX effect '{rel}' does not exist on disk",
                }],
                "warnings": [],
            }
        else:
            raw_bytes = disk.read_bytes()
            schema = forced_schema if forced_schema is not None else _detect_effect_schema(raw_bytes, rel)
            if schema == 2:
                if resolved_cli is not None:
                    res = _run_native_schema2_preflight(resolved_cli, raw_bytes, rel, tier, active_env)
                else:
                    res = analyze_schema2_effect_python(raw_bytes, rel, tier=tier)
            else:
                res = _analyze_schema1_effect(
                    raw_bytes,
                    rel,
                    atlas_obj=atlas_obj,
                    effect_compiler=resolved_cli,
                    env=active_env,
                )

        effects_out.append(res)
        analyzers_used.add(str(res.get("analyzer", "python_fallback")))
        total_errors += len(res.get("errors", []))
        total_warnings += len(res.get("warnings", []))
        if res.get("ok"):
            total_emitters += int(res.get("emitterCount", 0))
            total_groups += int(res.get("groupCount", 0))
            total_outputs += int(res.get("outputCount", 0))
            total_edges += int(res.get("deathEdgeCount", 0))
            t = res.get("totals", {})
            total_slots += int(t.get("maxLiveSlots", 0))
            total_hist += int(t.get("maxHistoryPoints", 0))
            total_pevents += int(t.get("maxParentEventsPerStep", 0))
            total_cascade += int(t.get("maxCascadeBirthRequestsPerStep", 0))
            mem = res.get("estimatedPeakMemoryBytes", {})
            total_cpu_b += int(mem.get("cpu", 0))
            total_ana_b += int(mem.get("analytic", 0))
            total_cmp_b += int(mem.get("compute", 0))

    passed_count = sum(1 for e in effects_out if e.get("ok"))
    failed_count = len(effects_out) - passed_count
    if len(analyzers_used) == 1:
        overall_analyzer = next(iter(analyzers_used))
    elif len(analyzers_used) > 1:
        overall_analyzer = "mixed"
    else:
        overall_analyzer = "nef1_cook_cli" if resolved_cli is not None else "python_fallback"

    return {
        "schemaVersion": 1,
        "ok": failed_count == 0,
        "project": str(resolved_project) if resolved_project is not None else None,
        "analyzer": overall_analyzer,
        "effectCompiler": str(resolved_cli) if resolved_cli is not None else None,
        "tier": tier,
        "tierName": _NEF1_TIER_NAMES[tier],
        "effectCount": len(effects_out),
        "passedCount": passed_count,
        "failedCount": failed_count,
        "errorCount": total_errors,
        "warningCount": total_warnings,
        "totals": {
            "emitterCount": total_emitters,
            "groupCount": total_groups,
            "outputCount": total_outputs,
            "deathEdgeCount": total_edges,
            "maxLiveSlots": total_slots,
            "maxHistoryPoints": total_hist,
            "maxParentEventsPerStep": total_pevents,
            "maxCascadeBirthRequestsPerStep": total_cascade,
            "estimatedPeakMemoryBytes": {
                "cpu": total_cpu_b,
                "analytic": total_ana_b,
                "compute": total_cmp_b,
            },
        },
        "effects": effects_out,
    }


def format_vfx_preflight_report(report: dict[str, Any]) -> str:
    """Render a concise human-readable VFX preflight & budget summary."""
    target_label = report.get("project") or "(standalone effect)"
    lines = [
        f"NovaEngine VFX Preflight: {target_label} "
        f"(analyzer={report['analyzer']}, tier={report['tierName']})"
    ]
    if not report["effects"]:
        lines.append("  No VFX effects found.")
    for eff in report["effects"]:
        badge = "PASS" if eff.get("ok") else "FAIL"
        schema_tag = f"schema-{eff.get('schema', '?')}"
        if eff.get("ok"):
            t = eff.get("totals", {})
            mem = eff.get("estimatedPeakMemoryBytes", {})
            lines.append(
                f"  [{badge}] {eff['path']} ({schema_tag}): "
                f"emitters={eff.get('emitterCount', 0)}, groups={eff.get('groupCount', 0)}, "
                f"maxLiveSlots={t.get('maxLiveSlots', 0)}, cpuBytes={mem.get('cpu', 0)}, "
                f"warnings={len(eff.get('warnings', []))}"
            )
        else:
            lines.append(f"  [{badge}] {eff['path']} ({schema_tag}): {len(eff.get('errors', []))} error(s)")
        for err in eff.get("errors", []):
            fp = err.get("fieldPath", "/")
            lines.append(f"    error [{err.get('code', 'error')}] {fp}: {err.get('message', '')}")
        for warn in eff.get("warnings", []):
            fp = warn.get("fieldPath", "/")
            lines.append(f"    warning [{warn.get('code', 'warning')}] {fp}: {warn.get('message', '')}")
    tot = report["totals"]
    mem_tot = tot["estimatedPeakMemoryBytes"]
    verdict = "PASS" if report["ok"] else "FAIL"
    lines.append(
        f"Totals: effects={report['effectCount']} (pass={report['passedCount']}, fail={report['failedCount']}), "
        f"emitters={tot['emitterCount']}, maxLiveSlots={tot['maxLiveSlots']}, "
        f"peakBytes(cpu={mem_tot['cpu']}, analytic={mem_tot['analytic']}, compute={mem_tot['compute']})"
    )
    lines.append(f"Result: {verdict} ({report['errorCount']} errors, {report['warningCount']} warnings)")
    return "\n".join(lines)


# ---------------------------------------------------------------------------
# Incremental Project Watcher (`nova_build.py dev`)
# ---------------------------------------------------------------------------

MIN_WATCH_INTERVAL_SECONDS = 0.02


@dataclass(frozen=True)
class FileFingerprint:
    rel_path: str
    domain: str
    mtime_ns: int
    size: int
    sha256: str


@dataclass(frozen=True)
class SnapshotDiff:
    added: tuple[str, ...]
    modified: tuple[str, ...]
    removed: tuple[str, ...]
    domains: tuple[str, ...]
    renamed: tuple[tuple[str, str], ...] = ()

    @property
    def has_changes(self) -> bool:
        return bool(self.added or self.modified or self.removed)

    def to_dict(self) -> dict[str, Any]:
        return {
            "added": list(self.added),
            "modified": list(self.modified),
            "removed": list(self.removed),
            "renamed": [[old, new] for old, new in self.renamed],
            "domains": list(self.domains),
        }


def classify_watch_domain(rel_path: str) -> str:
    """Map a project-relative POSIX path to its incremental validation domain."""
    norm = rel_path.replace("\\", "/").lstrip("./")
    if norm == "nova.project.json":
        return "manifest"
    head = norm.split("/", 1)[0].lower()
    lower = norm.lower()
    if head == "scripts" or lower.endswith(".das"):
        return "script"
    if head == "ui" or lower.endswith((".rml", ".rcss")) or lower.rsplit("/", 1)[-1] == "themes.json":
        return "ui"
    if head == "locales" or lower.endswith(".csv"):
        return "locales"
    if head == "vfx" or lower.endswith(".effect.json"):
        return "vfx"
    return "paths"


def capture_project_snapshot(
    project_dir: Path,
    previous: dict[str, FileFingerprint] | None = None,
) -> dict[str, FileFingerprint]:
    """Capture a deterministic fingerprint snapshot across tracked project domains."""
    root = project_dir.resolve()
    prev = previous or {}
    candidates: dict[str, Path] = {}

    # 1. Always track nova.project.json
    cfg_path = root / "nova.project.json"
    if cfg_path.is_file() and not is_symlink_or_junction(cfg_path):
        candidates["nova.project.json"] = cfg_path
        # Also track files declared in requiredProjectFiles (e.g. assets/, data/)
        try:
            cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
            if isinstance(cfg, dict) and isinstance(cfg.get("requiredProjectFiles"), list):
                for rel in cfg["requiredProjectFiles"]:
                    if not isinstance(rel, str) or not rel.strip():
                        continue
                    try:
                        p = safe_join(root, rel, label="requiredProjectFiles")
                    except PathTraversalError:
                        continue
                    if p.is_file() and not is_symlink_or_junction(p):
                        candidates[p.relative_to(root).as_posix()] = p
        except (OSError, ValueError):
            pass

    # 2. Walk standard developer directories: scripts/, ui/, locales/, vfx/
    for dirname in _WATCHED_DIRS:
        sub = root / dirname
        if not sub.is_dir() or is_symlink_or_junction(sub):
            continue
        for cur_root, dirnames, filenames in os.walk(sub, followlinks=False):
            dirnames[:] = sorted(
                d for d in dirnames
                if d not in _SKIP_DIR_NAMES
                and not d.startswith(".")
                and not is_symlink_or_junction(Path(cur_root) / d)
            )
            for fname in sorted(filenames):
                if fname.startswith(".") or fname.endswith((".pyc", ".pyo", ".tmp", ".swp")):
                    continue
                fpath = Path(cur_root) / fname
                if is_symlink_or_junction(fpath):
                    continue
                rel = fpath.relative_to(root).as_posix()
                candidates[rel] = fpath

    snapshot: dict[str, FileFingerprint] = {}
    for rel in sorted(candidates):
        fpath = candidates[rel]
        try:
            st = fpath.stat()
        except OSError:
            continue
        prev_fp = prev.get(rel)
        if (
            prev_fp is not None
            and st.st_size > _HASH_ALWAYS_MAX_BYTES
            and prev_fp.mtime_ns == st.st_mtime_ns
            and prev_fp.size == st.st_size
        ):
            digest = prev_fp.sha256
        else:
            try:
                raw = fpath.read_bytes()
            except OSError:
                continue
            digest = sha256_hex(raw)
        snapshot[rel] = FileFingerprint(
            rel_path=rel,
            domain=classify_watch_domain(rel),
            mtime_ns=st.st_mtime_ns,
            size=st.st_size,
            sha256=digest,
        )
    return snapshot


def diff_snapshots(
    previous: dict[str, FileFingerprint],
    current: dict[str, FileFingerprint],
) -> SnapshotDiff:
    """Compute added/modified/removed/renamed files and impacted validation domains."""
    prev_keys = set(previous.keys())
    curr_keys = set(current.keys())
    added = tuple(sorted(curr_keys - prev_keys))
    removed = tuple(sorted(prev_keys - curr_keys))
    modified = tuple(
        sorted(
            rel for rel in (prev_keys & curr_keys)
            if previous[rel].sha256 != current[rel].sha256
        )
    )

    # Pair exact content-hash matches between removed and added files as deterministic renames.
    removed_by_sig: dict[tuple[int, str], list[str]] = {}
    for rel in removed:
        fp = previous[rel]
        removed_by_sig.setdefault((fp.size, fp.sha256), []).append(rel)
    renamed_pairs: list[tuple[str, str]] = []
    for rel in added:
        fp = current[rel]
        bucket = removed_by_sig.get((fp.size, fp.sha256))
        if bucket:
            old_rel = bucket.pop(0)
            renamed_pairs.append((old_rel, rel))

    domains: set[str] = set()
    for rel in added + modified:
        domains.add(current[rel].domain)
    for rel in removed:
        domains.add(previous[rel].domain)
    return SnapshotDiff(
        added=added,
        modified=modified,
        removed=removed,
        domains=tuple(sorted(domains)),
        renamed=tuple(renamed_pairs),
    )


def _check_rcss_braces(rel: str, text: str) -> list[dict[str, Any]]:
    """Lightweight balanced-brace check for RCSS stylesheets."""
    depth = 0
    in_comment = False
    line = 1
    i = 0
    n = len(text)
    while i < n:
        ch = text[i]
        if ch == "\n":
            line += 1
            i += 1
            continue
        if in_comment:
            if ch == "*" and i + 1 < n and text[i + 1] == "/":
                in_comment = False
                i += 2
            else:
                i += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "*":
            in_comment = True
            i += 2
            continue
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth < 0:
                return [_make_diagnostic(
                    severity="error",
                    category="ui",
                    code="unbalanced_rcss_braces",
                    file=rel,
                    line=line,
                    message=f"Unexpected closing '}}' in RCSS stylesheet '{rel}'",
                )]
        i += 1
    if depth != 0:
        return [_make_diagnostic(
            severity="error",
            category="ui",
            code="unbalanced_rcss_braces",
            file=rel,
            line=line,
            message=f"Unclosed '{{' in RCSS stylesheet '{rel}' (brace depth={depth})",
        )]
    return []


def _is_valid_ui_theme_id(value: Any) -> bool:
    return isinstance(value, str) and bool(_UI_THEME_ID_RE.fullmatch(value)) and ".." not in value


def validate_ui_themes_json(rel: str, raw_bytes: bytes) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    """Validate ui/themes.json structure, theme IDs, and token fields (matching Runtime2D C++ parser)."""
    diags: list[dict[str, Any]] = []
    summary: dict[str, Any] = {
        "file": rel,
        "ok": False,
        "defaultTheme": None,
        "themeIds": [],
        "tokenCount": 0,
    }

    try:
        raw_text = raw_bytes.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="ui",
            code="malformed_ui_themes_json",
            file=rel,
            line=1,
            message=f"UI themes JSON '{rel}' is not valid UTF-8: {exc}",
        ))
        return diags, summary

    try:
        doc = json.loads(
            raw_text,
            parse_constant=_reject_json_constant,
            object_pairs_hook=_reject_duplicate_json_keys,
        )
    except json.JSONDecodeError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="ui",
            code="malformed_ui_themes_json",
            file=rel,
            line=exc.lineno,
            column=exc.colno,
            message=f"Malformed UI themes JSON: {exc.msg}",
        ))
        return diags, summary
    except ValueError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="ui",
            code="malformed_ui_themes_json",
            file=rel,
            line=1,
            message=f"Invalid UI themes JSON: {exc}",
        ))
        return diags, summary

    if not isinstance(doc, dict):
        diags.append(_make_diagnostic(
            severity="error",
            category="ui",
            code="invalid_ui_themes_schema",
            file=rel,
            line=1,
            message="UI themes JSON root must be an object",
        ))
        return diags, summary

    if "schemaVersion" in doc:
        sv = doc["schemaVersion"]
        if not _is_int_strict(sv) or sv != 1:
            diags.append(_make_diagnostic(
                severity="error",
                category="ui",
                code="invalid_ui_themes_schema",
                file=rel,
                line=_find_json_key_line(raw_text, "schemaVersion") or 1,
                message=f"schemaVersion must be integer 1, got {sv!r}",
            ))

    default_theme = doc.get("defaultTheme")
    has_default_theme = "defaultTheme" in doc
    if has_default_theme:
        if not _is_valid_ui_theme_id(default_theme):
            diags.append(_make_diagnostic(
                severity="error",
                category="ui",
                code="invalid_ui_theme_id",
                file=rel,
                line=_find_json_key_line(raw_text, "defaultTheme") or 1,
                message=f"defaultTheme must match ^[A-Za-z0-9][A-Za-z0-9._-]{{0,63}}$ without '..', got {default_theme!r}",
            ))
        else:
            summary["defaultTheme"] = default_theme

    themes = doc.get("themes")
    if not isinstance(themes, list) or not themes:
        diags.append(_make_diagnostic(
            severity="error",
            category="ui",
            code="invalid_ui_themes_schema",
            file=rel,
            line=_find_json_key_line(raw_text, "themes") or 1,
            message="'themes' must be a non-empty array of theme objects",
        ))
        return diags, summary

    seen_theme_ids: set[str] = set()
    valid_theme_ids: list[str] = []
    total_tokens = 0

    for idx, theme_obj in enumerate(themes):
        tpath = f"/themes/{idx}"
        if not isinstance(theme_obj, dict):
            diags.append(_make_diagnostic(
                severity="error",
                category="ui",
                code="invalid_ui_themes_schema",
                file=rel,
                line=_find_json_key_line(raw_text, "themes") or 1,
                message=f"{tpath} must be a JSON object",
            ))
            continue

        raw_id = theme_obj.get("id", theme_obj.get("themeId"))
        if not _is_valid_ui_theme_id(raw_id):
            diags.append(_make_diagnostic(
                severity="error",
                category="ui",
                code="invalid_ui_theme_id",
                file=rel,
                line=_find_json_key_line(raw_text, "id") or 1,
                message=f"{tpath}.id must match ^[A-Za-z0-9][A-Za-z0-9._-]{{0,63}}$ without '..', got {raw_id!r}",
            ))
            theme_label = f"themes[{idx}]"
        else:
            theme_label = raw_id
            if raw_id in seen_theme_ids:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="ui",
                    code="duplicate_ui_theme_id",
                    file=rel,
                    line=_find_json_key_line(raw_text, raw_id) or 1,
                    message=f"Duplicate UI theme id '{raw_id}' at {tpath}",
                ))
            else:
                seen_theme_ids.add(raw_id)
                valid_theme_ids.append(raw_id)

        for bool_field in ("verifyCriticalHitTargets", "applyStylesheet", "isInlineStylesheet"):
            if bool_field in theme_obj and not isinstance(theme_obj[bool_field], bool):
                diags.append(_make_diagnostic(
                    severity="error",
                    category="ui",
                    code="invalid_ui_themes_schema",
                    file=rel,
                    line=_find_json_key_line(raw_text, bool_field) or 1,
                    message=f"Theme '{theme_label}' field '{bool_field}' must be a boolean",
                ))
        if "stylesheet" in theme_obj and not isinstance(theme_obj["stylesheet"], str):
            diags.append(_make_diagnostic(
                severity="error",
                category="ui",
                code="invalid_ui_themes_schema",
                file=rel,
                line=_find_json_key_line(raw_text, "stylesheet") or 1,
                message=f"Theme '{theme_label}' field 'stylesheet' must be a string",
            ))

        tokens = theme_obj.get("tokens")
        if tokens is None:
            diags.append(_make_diagnostic(
                severity="error",
                category="ui",
                code="invalid_ui_theme_token",
                file=rel,
                line=_find_json_key_line(raw_text, theme_label) or 1,
                message=f"Theme '{theme_label}' is missing required 'tokens' array",
            ))
            continue
        if not isinstance(tokens, list):
            diags.append(_make_diagnostic(
                severity="error",
                category="ui",
                code="invalid_ui_theme_token",
                file=rel,
                line=_find_json_key_line(raw_text, "tokens") or 1,
                message=f"Theme '{theme_label}' field 'tokens' must be an array",
            ))
            continue

        seen_tok_names: set[str] = set()
        for tidx, tok in enumerate(tokens):
            tok_path = f"{tpath}/tokens/{tidx}"
            if not isinstance(tok, dict):
                diags.append(_make_diagnostic(
                    severity="error",
                    category="ui",
                    code="invalid_ui_theme_token",
                    file=rel,
                    line=_find_json_key_line(raw_text, "tokens") or 1,
                    message=f"{tok_path} in theme '{theme_label}' must be an object",
                ))
                continue

            tname = tok.get("name")
            if not isinstance(tname, str) or not tname.strip() or len(tname.encode("utf-8")) >= 64:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="ui",
                    code="invalid_ui_theme_token",
                    file=rel,
                    line=_find_json_key_line(raw_text, "name") or 1,
                    message=f"{tok_path}.name in theme '{theme_label}' must be a non-empty string (<64 UTF-8 bytes)",
                ))
                continue
            if tname in seen_tok_names:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="ui",
                    code="invalid_ui_theme_token",
                    file=rel,
                    line=_find_json_key_line(raw_text, tname) or 1,
                    message=f"Duplicate token name '{tname}' in theme '{theme_label}'",
                ))
                continue
            seen_tok_names.add(tname)

            raw_kind = tok.get("kind", tok.get("type"))
            has_val = "value" in tok
            val = tok.get("value")
            has_rgb = all(ch in tok for ch in ("r", "g", "b"))
            if raw_kind is None:
                kind = "color" if (isinstance(val, str) or has_rgb) else "spacing"
            elif isinstance(raw_kind, str) and raw_kind in _UI_THEME_TOKEN_KINDS:
                kind = raw_kind
            else:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="ui",
                    code="invalid_ui_theme_token",
                    file=rel,
                    line=_find_json_key_line(raw_text, tname) or 1,
                    message=(
                        f"Token '{tname}' in theme '{theme_label}' has unsupported kind {raw_kind!r} "
                        f"(expected one of {sorted(_UI_THEME_TOKEN_KINDS)})"
                    ),
                ))
                continue

            if kind == "color":
                if has_val and isinstance(val, str):
                    if not _UI_HEX_COLOR_RE.fullmatch(val):
                        diags.append(_make_diagnostic(
                            severity="error",
                            category="ui",
                            code="invalid_ui_theme_token",
                            file=rel,
                            line=_find_json_key_line(raw_text, tname) or 1,
                            message=(
                                f"Color token '{tname}' in theme '{theme_label}' must be #RRGGBB or #RRGGBBAA, "
                                f"got {val!r}"
                            ),
                        ))
                        continue
                elif has_rgb:
                    chan_vals = [tok["r"], tok["g"], tok["b"], tok.get("a", 255)]
                    if not all(_is_finite_number(c) and 0.0 <= float(c) <= 255.0 for c in chan_vals):
                        diags.append(_make_diagnostic(
                            severity="error",
                            category="ui",
                            code="invalid_ui_theme_token",
                            file=rel,
                            line=_find_json_key_line(raw_text, tname) or 1,
                            message=f"Color token '{tname}' in theme '{theme_label}' RGBA channels must be in 0..255",
                        ))
                        continue
                else:
                    diags.append(_make_diagnostic(
                        severity="error",
                        category="ui",
                        code="invalid_ui_theme_token",
                        file=rel,
                        line=_find_json_key_line(raw_text, tname) or 1,
                        message=f"Color token '{tname}' in theme '{theme_label}' requires hex 'value' or r/g/b fields",
                    ))
                    continue
            elif kind in ("spacing", "spacingPx"):
                if not (has_val and _is_finite_number(val)):
                    diags.append(_make_diagnostic(
                        severity="error",
                        category="ui",
                        code="invalid_ui_theme_token",
                        file=rel,
                        line=_find_json_key_line(raw_text, tname) or 1,
                        message=f"Spacing token '{tname}' in theme '{theme_label}' requires a finite numeric 'value'",
                    ))
                    continue
            elif kind in ("fontScale", "font_scale"):
                if not (has_val and _is_finite_number(val) and float(val) > 0.0):
                    diags.append(_make_diagnostic(
                        severity="error",
                        category="ui",
                        code="invalid_ui_theme_token",
                        file=rel,
                        line=_find_json_key_line(raw_text, tname) or 1,
                        message=f"Font scale token '{tname}' in theme '{theme_label}' requires a positive numeric 'value'",
                    ))
                    continue
            total_tokens += 1

    if has_default_theme and _is_valid_ui_theme_id(default_theme) and valid_theme_ids:
        if default_theme not in seen_theme_ids:
            diags.append(_make_diagnostic(
                severity="error",
                category="ui",
                code="invalid_ui_theme_id",
                file=rel,
                line=_find_json_key_line(raw_text, "defaultTheme") or 1,
                message=(
                    f"defaultTheme '{default_theme}' is not declared in themes[] "
                    f"(available: {', '.join(valid_theme_ids)})"
                ),
            ))

    summary["themeIds"] = valid_theme_ids
    summary["tokenCount"] = total_tokens
    summary["ok"] = not any(d["severity"] == "error" for d in diags)
    return diags, summary


def _validate_ui_domain(root: Path, project_cfg: dict[str, Any]) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    """Validate project UI .rml, .rcss, and ui/themes.json files incrementally."""
    diags: list[dict[str, Any]] = []
    req_files = [
        p for p in project_cfg.get("requiredProjectFiles", [])
        if isinstance(p, str)
    ]
    rml_rel = project_cfg.get("uiRml") or next((p for p in sorted(req_files) if p.lower().endswith(".rml")), None)
    rcss_rel = project_cfg.get("uiRcss") or next((p for p in sorted(req_files) if p.lower().endswith(".rcss")), None)

    ui_rmls: list[str] = []
    ui_rcsss: list[str] = []
    if isinstance(rml_rel, str):
        ui_rmls.append(rml_rel)
    if isinstance(rcss_rel, str):
        ui_rcsss.append(rcss_rel)
    ui_dir = root / "ui"
    if ui_dir.is_dir() and not ui_dir.is_symlink():
        for p in sorted(ui_dir.rglob("*")):
            if not p.is_file() or p.is_symlink():
                continue
            rel = p.relative_to(root).as_posix()
            if rel.lower().endswith(".rml") and rel not in ui_rmls:
                ui_rmls.append(rel)
            elif rel.lower().endswith(".rcss") and rel not in ui_rcsss:
                ui_rcsss.append(rel)

    if not ui_rmls:
        diags.append(_make_diagnostic(
            severity="error",
            category="ui",
            code="missing_ui_rml",
            file="nova.project.json",
            line=1,
            message="Project requires a non-empty .rml UI layout listed in requiredProjectFiles (uiRml)",
        ))
    for rel in ui_rmls:
        try:
            disk = safe_join(root, rel, label="ui rml")
        except PathTraversalError as exc:
            diags.append(_make_diagnostic(severity="error", category="ui", code="invalid_ui_rml", file=rel, line=1, message=str(exc)))
            continue
        if not disk.is_file():
            diags.append(_make_diagnostic(severity="error", category="ui", code="missing_ui_rml", file=rel, line=1, message=f"Missing UI RML layout '{rel}'"))
            continue
        try:
            text = disk.read_text(encoding="utf-8-sig")
        except (OSError, UnicodeDecodeError) as exc:
            diags.append(_make_diagnostic(severity="error", category="ui", code="invalid_ui_rml", file=rel, line=1, message=f"UI RML '{rel}' is not valid UTF-8: {exc}"))
            continue
        if not text.strip() or "<rml" not in text.lower() or "<body" not in text.lower():
            diags.append(_make_diagnostic(severity="error", category="ui", code="invalid_ui_rml", file=rel, line=1, message=f"UI RML layout '{rel}' must contain valid <rml> and <body> elements"))

    if not ui_rcsss:
        diags.append(_make_diagnostic(
            severity="error",
            category="ui",
            code="missing_ui_rcss",
            file="nova.project.json",
            line=1,
            message="Project requires a non-empty .rcss stylesheet listed in requiredProjectFiles (uiRcss)",
        ))
    for rel in ui_rcsss:
        try:
            disk = safe_join(root, rel, label="ui rcss")
        except PathTraversalError as exc:
            diags.append(_make_diagnostic(severity="error", category="ui", code="invalid_ui_rcss", file=rel, line=1, message=str(exc)))
            continue
        if not disk.is_file():
            diags.append(_make_diagnostic(severity="error", category="ui", code="missing_ui_rcss", file=rel, line=1, message=f"Missing UI RCSS stylesheet '{rel}'"))
            continue
        try:
            text = disk.read_text(encoding="utf-8-sig")
        except (OSError, UnicodeDecodeError) as exc:
            diags.append(_make_diagnostic(severity="error", category="ui", code="invalid_ui_rcss", file=rel, line=1, message=f"UI RCSS '{rel}' is not valid UTF-8: {exc}"))
            continue
        if not text.strip():
            diags.append(_make_diagnostic(severity="error", category="ui", code="invalid_ui_rcss", file=rel, line=1, message=f"UI RCSS stylesheet '{rel}' must not be empty"))
        else:
            diags.extend(_check_rcss_braces(rel, text))

    # Validate ui/themes.json (explicitly declared or present in ui/themes.json).
    explicit_theme_files: list[str] = []
    ui_cfg = project_cfg.get("ui") if isinstance(project_cfg.get("ui"), dict) else {}
    r2d_cfg = project_cfg.get("runtime2d") if isinstance(project_cfg.get("runtime2d"), dict) else {}
    for cand in (ui_cfg.get("themesJson"), r2d_cfg.get("uiThemesJson"), project_cfg.get("uiThemesJson")):
        if isinstance(cand, str) and cand.strip():
            norm = cand.strip().replace("\\", "/")
            if norm not in explicit_theme_files:
                explicit_theme_files.append(norm)

    theme_files: list[tuple[str, bool]] = [(rel, True) for rel in explicit_theme_files]
    default_themes_disk = root / "ui" / "themes.json"
    if (
        default_themes_disk.is_file()
        and not default_themes_disk.is_symlink()
        and "ui/themes.json" not in explicit_theme_files
    ):
        theme_files.append(("ui/themes.json", False))

    theme_summaries: list[dict[str, Any]] = []
    for rel, required in theme_files:
        try:
            disk = safe_join(root, rel, label="ui themes json")
        except PathTraversalError as exc:
            diags.append(_make_diagnostic(
                severity="error", category="ui", code="invalid_ui_themes_schema",
                file=rel, line=1, message=str(exc),
            ))
            theme_summaries.append({"file": rel, "ok": False, "defaultTheme": None, "themeIds": [], "tokenCount": 0})
            continue
        if not disk.is_file() or disk.is_symlink():
            if required:
                diags.append(_make_diagnostic(
                    severity="error", category="ui", code="missing_ui_themes_json",
                    file=rel, line=1, message=f"Missing UI themes JSON '{rel}'",
                ))
                theme_summaries.append({"file": rel, "ok": False, "defaultTheme": None, "themeIds": [], "tokenCount": 0})
            continue
        t_diags, t_sum = validate_ui_themes_json(rel, disk.read_bytes())
        diags.extend(t_diags)
        theme_summaries.append(t_sum)

    all_theme_ids: list[str] = []
    for ts in theme_summaries:
        for tid in ts["themeIds"]:
            if tid not in all_theme_ids:
                all_theme_ids.append(tid)
    ui_themes_summary: dict[str, Any] = {
        "present": len(theme_summaries) > 0,
        "ok": all(ts["ok"] for ts in theme_summaries),
        "files": [ts["file"] for ts in theme_summaries],
        "defaultTheme": next((ts["defaultTheme"] for ts in theme_summaries if ts["defaultTheme"]), None),
        "themeIds": all_theme_ids,
        "tokenCount": sum(int(ts["tokenCount"]) for ts in theme_summaries),
    }
    return diags, ui_themes_summary


def _validate_script_domain(
    root: Path,
    project_cfg: dict[str, Any],
    *,
    runner: Path | None,
) -> list[dict[str, Any]]:
    """Validate project scripts incrementally."""
    diags: list[dict[str, Any]] = []
    validated_deps: dict[str, Path] = {}
    for rel in project_cfg.get("requiredProjectFiles", []):
        if isinstance(rel, str):
            try:
                p = safe_join(root, rel, label="requiredProjectFiles")
            except PathTraversalError:
                continue
            if p.is_file():
                validated_deps[rel] = p
    try:
        entry_rel = _resolve_runtime2d_entry(project_cfg, validated_deps, stage="01_validate_config")
    except Exception as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="script",
            code=getattr(exc, "code", "missing_entry_script"),
            file="nova.project.json",
            line=1,
            message=getattr(exc, "message", str(exc)),
        ))
        return diags

    script_bytes = validated_deps[entry_rel].read_bytes()
    if len(script_bytes) > 1024 * 1024:
        diags.append(_make_diagnostic(
            severity="error", category="script", code="script_too_large",
            file=entry_rel, line=1, message=f"Entry script '{entry_rel}' exceeds 1 MiB",
        ))
        return diags
    try:
        script_text = script_bytes.decode("utf-8").removeprefix("\ufeff")
    except UnicodeDecodeError as exc:
        diags.append(_make_diagnostic(
            severity="error", category="script", code="invalid_script_utf8",
            file=entry_rel, line=1, message=f"Invalid UTF-8 in '{entry_rel}': {exc}",
        ))
        return diags
    if not script_text.strip() or "\x00" in script_text:
        diags.append(_make_diagnostic(
            severity="error", category="script", code="invalid_script_source",
            file=entry_rel, line=1, message=f"Entry script '{entry_rel}' is empty or contains NUL bytes",
        ))
        return diags
    diags.extend(_check_dascript_syntax_and_entry(entry_rel, script_text))
    if runner is not None:
        from .check_script import check_project_script

        runner_res = check_project_script(root, runner)
        if not runner_res["ok"]:
            diags.append(_make_diagnostic(
                severity="error",
                category="script",
                code=str(runner_res.get("code", "script_compile_failed")),
                file=entry_rel,
                line=runner_res.get("line") or 1,
                column=runner_res.get("column"),
                message=str(runner_res.get("message", "Script runner failed")),
            ))
    return diags


def _validate_locales_domain(root: Path, project_cfg: dict[str, Any]) -> list[dict[str, Any]]:
    """Validate locale CSV tables and fallback graph incrementally."""
    diags: list[dict[str, Any]] = []
    validated_deps: dict[str, Path] = {}
    for rel in project_cfg.get("requiredProjectFiles", []):
        if isinstance(rel, str):
            try:
                p = safe_join(root, rel, label="requiredProjectFiles")
            except PathTraversalError:
                continue
            if p.is_file():
                validated_deps[rel] = p

    loc_cfg = project_cfg.get("locales", {})
    if not isinstance(loc_cfg, dict):
        diags.append(_make_diagnostic(
            severity="error", category="locales", code="invalid_locales_config",
            file="nova.project.json", line=1, message="'locales' must be a JSON object",
        ))
        return diags

    locale_files = dict(loc_cfg)
    for tag in FIXED_LOCALES.values():
        if tag not in locale_files:
            matches = [p for p in validated_deps if p.rsplit("/", 1)[-1].lower() == tag.lower() + ".csv"]
            if len(matches) == 1:
                locale_files[tag] = matches[0]

    locale_key_sets: dict[str, tuple[str, set[str]]] = {}
    for tag, loc_rel in sorted(locale_files.items()):
        if not isinstance(loc_rel, str) or loc_rel not in validated_deps:
            diags.append(_make_diagnostic(
                severity="error", category="locales", code="missing_locale_file",
                file="nova.project.json", line=1,
                message=f"Locale '{tag}' file '{loc_rel}' missing or not in requiredProjectFiles",
            ))
            continue
        csv_diags, key_set = _check_locale_csv_diagnostics(loc_rel, validated_deps[loc_rel].read_bytes())
        diags.extend(csv_diags)
        locale_key_sets[tag] = (loc_rel, key_set)

    if len(locale_key_sets) > 1:
        all_keys: set[str] = set()
        for _, ks in locale_key_sets.values():
            all_keys.update(ks)
        for tag, (loc_rel, ks) in sorted(locale_key_sets.items()):
            missing = sorted(all_keys - ks)
            if missing:
                sample = ", ".join(missing[:5])
                suffix = f" (+{len(missing) - 5} more)" if len(missing) > 5 else ""
                diags.append(_make_diagnostic(
                    severity="warning", category="locales", code="locale_missing_keys",
                    file=loc_rel, line=1,
                    message=f"Locale '{tag}' is missing {len(missing)} key(s): {sample}{suffix}",
                ))

    r2d = project_cfg.get("runtime2d") if isinstance(project_cfg.get("runtime2d"), dict) else {}
    graph_rel = r2d.get("localeFallbackGraphJson")
    graph_obj: Any = None
    graph_ok = True
    if "localeFallbackGraphJson" in r2d:
        if not isinstance(graph_rel, str) or graph_rel not in validated_deps:
            diags.append(_make_diagnostic(
                severity="error", category="locales", code="missing_locale_graph",
                file="nova.project.json", line=1,
                message=f"runtime2d.localeFallbackGraphJson '{graph_rel}' missing or not in requiredProjectFiles",
            ))
            graph_ok = False
        else:
            try:
                graph_obj = json.loads(
                    validated_deps[graph_rel].read_text(encoding="utf-8-sig"),
                    parse_constant=_reject_json_constant,
                    object_pairs_hook=_reject_duplicate_json_keys,
                )
            except json.JSONDecodeError as exc:
                diags.append(_make_diagnostic(
                    severity="error", category="locales", code="malformed_locale_graph",
                    file=graph_rel, line=exc.lineno, column=exc.colno,
                    message=f"Malformed locale graph JSON: {exc.msg}",
                ))
                graph_ok = False
            except ValueError as exc:
                diags.append(_make_diagnostic(
                    severity="error", category="locales", code="invalid_locale_graph",
                    file=graph_rel, line=1, message=f"Invalid locale graph JSON: {exc}",
                ))
                graph_ok = False
    if graph_ok:
        try:
            resolve_locale_graph(r2d, locale_files, graph_obj)
        except ValueError as exc:
            err_file = graph_rel if isinstance(graph_rel, str) and graph_rel in validated_deps else "nova.project.json"
            diags.append(_make_diagnostic(
                severity="error", category="locales", code="invalid_locale_graph",
                file=err_file, line=1, message=str(exc),
            ))
    return diags


def _vfx_diagnostics_from_effect(eff: dict[str, Any]) -> list[dict[str, Any]]:
    """Convert a single VFX preflight effect report into structured watch diagnostics."""
    diags: list[dict[str, Any]] = []
    rel = str(eff.get("path", "vfx"))
    for err in eff.get("errors", []):
        diag = _make_diagnostic(
            severity="error",
            category="vfx",
            code=str(err.get("code", "vfx_error")),
            file=rel,
            line=err.get("line") or 1,
            column=err.get("column"),
            message=str(err.get("message", "VFX preflight error")),
        )
        if "emitterId" in err:
            diag["emitterId"] = err["emitterId"]
        if "fieldPath" in err:
            diag["fieldPath"] = err["fieldPath"]
        if "idChain" in err:
            diag["idChain"] = list(err["idChain"])
        diags.append(diag)
    for warn in eff.get("warnings", []):
        diag = _make_diagnostic(
            severity="warning",
            category="vfx",
            code=str(warn.get("code", "vfx_warning")),
            file=rel,
            line=1,
            message=str(warn.get("message", "VFX preflight warning")),
        )
        if "emitterId" in warn:
            diag["emitterId"] = warn["emitterId"]
        if "fieldPath" in warn:
            diag["fieldPath"] = warn["fieldPath"]
        diags.append(diag)
    return diags


def _validate_vfx_domain(
    root: Path,
    *,
    effect_compiler: Path | None,
    env: dict[str, str],
) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    """Validate all project VFX effects using run_vfx_preflight and return diagnostics + report."""
    pf = run_vfx_preflight(root, effect_compiler=effect_compiler, env=env)
    diags: list[dict[str, Any]] = []
    for eff in pf["effects"]:
        diags.extend(_vfx_diagnostics_from_effect(eff))
    return diags, pf


def _is_vfx_effect_candidate(rel: str) -> bool:
    norm = rel.replace("\\", "/").lstrip("./").lower()
    return norm.endswith(".effect.json") or (norm.startswith("vfx/") and norm.endswith(".json"))


def _summarize_vfx_preflight_cache(
    effect_reports: dict[str, dict[str, Any]],
    *,
    analyzer: str,
    tier: int,
    tier_name: str,
    targeted: list[str],
) -> dict[str, Any]:
    """Build a structured per-tick VFX preflight summary (emitters, budgets, cycle diagnostics)."""
    effects_summary: list[dict[str, Any]] = []
    total_emitters = 0
    total_groups = 0
    total_outputs = 0
    total_edges = 0
    total_slots = 0
    total_hist = 0
    total_pevents = 0
    total_cascade = 0
    total_cpu_b = 0
    total_ana_b = 0
    total_cmp_b = 0
    total_errors = 0
    total_warnings = 0
    passed_count = 0
    cycle_errors_all: list[dict[str, Any]] = []

    for rel in sorted(effect_reports):
        eff = effect_reports[rel]
        ok = bool(eff.get("ok", False))
        errs = list(eff.get("errors", []))
        warns = list(eff.get("warnings", []))
        total_errors += len(errs)
        total_warnings += len(warns)
        if ok:
            passed_count += 1
            total_emitters += int(eff.get("emitterCount", 0))
            total_groups += int(eff.get("groupCount", 0))
            total_outputs += int(eff.get("outputCount", 0))
            total_edges += int(eff.get("deathEdgeCount", 0))
            t = eff.get("totals", {})
            total_slots += int(t.get("maxLiveSlots", 0))
            total_hist += int(t.get("maxHistoryPoints", 0))
            total_pevents += int(t.get("maxParentEventsPerStep", 0))
            total_cascade += int(t.get("maxCascadeBirthRequestsPerStep", 0))
            mem = eff.get("estimatedPeakMemoryBytes", {})
            total_cpu_b += int(mem.get("cpu", 0))
            total_ana_b += int(mem.get("analytic", 0))
            total_cmp_b += int(mem.get("compute", 0))

        eff_cycles: list[dict[str, Any]] = []
        for err in errs:
            code = str(err.get("code", ""))
            if code in ("dependency_cycle", "self_reference", "cascade_depth_exceeded"):
                cyc_item: dict[str, Any] = {
                    "path": rel,
                    "code": code,
                    "emitterId": int(err.get("emitterId", 0)),
                    "fieldPath": str(err.get("fieldPath", "/")),
                    "message": str(err.get("message", "")),
                }
                if "idChain" in err and isinstance(err["idChain"], list):
                    cyc_item["idChain"] = list(err["idChain"])
                eff_cycles.append(cyc_item)
                cycle_errors_all.append(cyc_item)

        t_eff = eff.get("totals", {})
        mem_eff = eff.get("estimatedPeakMemoryBytes", {})
        effects_summary.append({
            "path": rel,
            "schema": int(eff.get("schema", 2)),
            "ok": ok,
            "analyzer": str(eff.get("analyzer", analyzer)),
            "emitterCount": int(eff.get("emitterCount", 0)),
            "groupCount": int(eff.get("groupCount", 0)),
            "outputCount": int(eff.get("outputCount", 0)),
            "deathEdgeCount": int(eff.get("deathEdgeCount", 0)),
            "maxCascadeDepth": int(eff.get("maxCascadeDepth", 0)),
            "maxLiveSlots": int(t_eff.get("maxLiveSlots", 0)),
            "maxHistoryPoints": int(t_eff.get("maxHistoryPoints", 0)),
            "estimatedPeakMemoryBytes": {
                "cpu": int(mem_eff.get("cpu", 0)),
                "analytic": int(mem_eff.get("analytic", 0)),
                "compute": int(mem_eff.get("compute", 0)),
            },
            "errorCount": len(errs),
            "warningCount": len(warns),
            "cycleErrors": eff_cycles,
            "errors": errs,
            "warnings": warns,
        })

    effect_count = len(effects_summary)
    failed_count = effect_count - passed_count
    return {
        "ok": failed_count == 0,
        "analyzer": analyzer,
        "tier": tier,
        "tierName": tier_name,
        "targeted": sorted(targeted),
        "effectCount": effect_count,
        "passedCount": passed_count,
        "failedCount": failed_count,
        "errorCount": total_errors,
        "warningCount": total_warnings,
        "cycleCount": len(cycle_errors_all),
        "cycleErrors": cycle_errors_all,
        "totals": {
            "emitterCount": total_emitters,
            "groupCount": total_groups,
            "outputCount": total_outputs,
            "deathEdgeCount": total_edges,
            "maxLiveSlots": total_slots,
            "maxHistoryPoints": total_hist,
            "maxParentEventsPerStep": total_pevents,
            "maxCascadeBirthRequestsPerStep": total_cascade,
            "estimatedPeakMemoryBytes": {
                "cpu": total_cpu_b,
                "analytic": total_ana_b,
                "compute": total_cmp_b,
            },
        },
        "effects": effects_summary,
    }


def _collect_manifest_referenced_paths(cfg: dict[str, Any]) -> set[str]:
    """Return normalized POSIX relative paths explicitly referenced by nova.project.json."""
    refs: set[str] = set()

    def _add(val: Any) -> None:
        if isinstance(val, str) and val.strip():
            refs.add(val.replace("\\", "/").lstrip("./"))

    for key in ("entryScript", "uiRml", "uiRcss"):
        _add(cfg.get(key))
    req = cfg.get("requiredProjectFiles")
    if isinstance(req, list):
        for item in req:
            _add(item)
    locales = cfg.get("locales")
    if isinstance(locales, dict):
        for item in locales.values():
            _add(item)
    r2d = cfg.get("runtime2d")
    if isinstance(r2d, dict):
        for key in ("atlasManifestJson", "actionMapJson", "localeFallbackGraphJson"):
            _add(r2d.get(key))
    return refs


class DevWatchSession:
    """Stateful incremental watch session tracking per-domain diagnostics & file fingerprints."""

    def __init__(
        self,
        project_dir: Path,
        *,
        runner: Path | None = None,
        effect_compiler: Path | None = None,
        env: dict[str, str] | None = None,
        debounce_seconds: float = 0.0,
        clock_fn: Callable[[], float] = time.monotonic,
    ) -> None:
        if not _is_finite_number(debounce_seconds) or float(debounce_seconds) < 0.0:
            raise DevWatchError(
                "invalid_debounce",
                f"debounce_seconds must be a non-negative finite number, got {debounce_seconds!r}",
            )
        raw = Path(project_dir)
        if not raw.exists() or not raw.is_dir():
            raise DevWatchError("missing_project_dir", f"Project directory does not exist: {raw}")
        self.project_dir: Path = raw.resolve()
        self.runner = runner
        self.effect_compiler = effect_compiler
        self.env = dict(os.environ if env is None else env)
        self.debounce_seconds: float = float(debounce_seconds)
        self._clock_fn: Callable[[], float] = clock_fn
        self._pending_snapshot: dict[str, FileFingerprint] | None = None
        self._pending_since: float | None = None
        self.cycle: int = 0
        self.snapshot: dict[str, FileFingerprint] = {}
        self._domain_diags: dict[str, list[dict[str, Any]]] = {d: [] for d in WATCH_DOMAINS}
        self._vfx_effect_reports: dict[str, dict[str, Any]] = {}
        self._vfx_analyzer: str = "python_fallback"
        self._vfx_tier: int = 0
        self._vfx_tier_name: str = _NEF1_TIER_NAMES[0]
        self._ui_themes_summary: dict[str, Any] = {
            "present": False,
            "ok": True,
            "files": [],
            "defaultTheme": None,
            "themeIds": [],
            "tokenCount": 0,
        }

    def _load_cfg_if_valid(self) -> dict[str, Any] | None:
        cfg_path = self.project_dir / "nova.project.json"
        if not cfg_path.is_file() or cfg_path.is_symlink():
            return None
        try:
            obj = json.loads(
                cfg_path.read_text(encoding="utf-8"),
                parse_constant=_reject_json_constant,
                object_pairs_hook=_reject_duplicate_json_keys,
            )
            return obj if isinstance(obj, dict) else None
        except (OSError, ValueError):
            return None

    def _rebuild_vfx_diags_from_cache(self) -> None:
        diags: list[dict[str, Any]] = []
        for rel in sorted(self._vfx_effect_reports):
            diags.extend(_vfx_diagnostics_from_effect(self._vfx_effect_reports[rel]))
        self._domain_diags["vfx"] = diags

    def _run_full_vfx_preflight(self) -> list[str]:
        vfx_diags, pf = _validate_vfx_domain(
            self.project_dir,
            effect_compiler=self.effect_compiler,
            env=self.env,
        )
        self._vfx_effect_reports = {str(eff.get("path", "")): eff for eff in pf["effects"]}
        self._vfx_analyzer = str(pf.get("analyzer", "python_fallback"))
        self._vfx_tier = int(pf.get("tier", 0))
        self._vfx_tier_name = str(pf.get("tierName", _NEF1_TIER_NAMES[0]))
        self._domain_diags["vfx"] = vfx_diags
        return sorted(self._vfx_effect_reports.keys())

    def _run_targeted_vfx_preflight(self, diff: SnapshotDiff) -> list[str]:
        """Run targeted vfx-preflight only on added/modified VFX effect files."""
        removed_vfx = [rel for rel in diff.removed if _is_vfx_effect_candidate(rel)]
        changed_vfx = sorted({rel for rel in (diff.added + diff.modified) if _is_vfx_effect_candidate(rel)})

        for rel in removed_vfx:
            self._vfx_effect_reports.pop(rel, None)

        targeted: list[str] = []
        for rel in changed_vfx:
            try:
                pf = run_vfx_preflight(
                    self.project_dir,
                    effect_path=Path(rel),
                    tier=self._vfx_tier,
                    effect_compiler=self.effect_compiler,
                    env=self.env,
                )
            except DevWatchError as exc:
                if exc.code in ("missing_effect_file", "not_a_file"):
                    # File was deleted/renamed concurrently between snapshot and preflight.
                    self._vfx_effect_reports.pop(rel, None)
                    continue
                raise
            self._vfx_analyzer = str(pf.get("analyzer", self._vfx_analyzer))
            for eff in pf["effects"]:
                self._vfx_effect_reports[str(eff.get("path", rel))] = eff
                targeted.append(str(eff.get("path", rel)))

        # If a non-effect file under vfx/ changed without matching candidate, preserve existing cache cleanly.
        self._rebuild_vfx_diags_from_cache()
        return sorted(set(targeted))

    def _run_full_validation(self) -> list[str]:
        res = run_project_check(
            self.project_dir,
            runner=self.runner,
            effect_compiler=self.effect_compiler,
            env=self.env,
        )
        buckets: dict[str, list[dict[str, Any]]] = {d: [] for d in WATCH_DOMAINS}
        for diag in res["diagnostics"]:
            cat = str(diag.get("category", "manifest"))
            code = str(diag.get("code", ""))
            if code in _UI_DIAG_CODES:
                remapped = dict(diag)
                remapped["category"] = "ui"
                buckets["ui"].append(remapped)
            elif cat in buckets and cat != "vfx":
                buckets[cat].append(diag)

        # Run dedicated UI (RML/RCSS/themes.json) check & VFX preflight (catches Schema-2 cycles/budgets).
        cfg = self._load_cfg_if_valid()
        targeted_vfx: list[str] = []
        if cfg is not None:
            ui_diags, ui_themes = _validate_ui_domain(self.project_dir, cfg)
            buckets["ui"] = ui_diags
            self._ui_themes_summary = ui_themes
            self._domain_diags = buckets
            targeted_vfx = self._run_full_vfx_preflight()
        else:
            # Preserve any VFX diagnostics from run_project_check when manifest itself is invalid.
            self._ui_themes_summary = {
                "present": False,
                "ok": True,
                "files": [],
                "defaultTheme": None,
                "themeIds": [],
                "tokenCount": 0,
            }
            self._vfx_effect_reports = {}
            buckets["vfx"] = [d for d in res["diagnostics"] if d.get("category") == "vfx"]
            self._domain_diags = buckets
        return targeted_vfx

    def _build_event(
        self,
        *,
        event_kind: str,
        diff: SnapshotDiff,
        validated_domains: list[str],
        skipped_domains: list[str],
        incremental: bool,
        elapsed_ms: float,
        targeted_vfx: list[str],
    ) -> dict[str, Any]:
        all_diags: list[dict[str, Any]] = []
        checks: dict[str, dict[str, Any]] = {}
        for dom in WATCH_DOMAINS:
            dom_diags = self._domain_diags.get(dom, [])
            all_diags.extend(dom_diags)
            errs = sum(1 for d in dom_diags if d["severity"] == "error")
            warns = sum(1 for d in dom_diags if d["severity"] == "warning")
            checks[dom] = {"ok": errs == 0, "errors": errs, "warnings": warns}
        total_err = sum(c["errors"] for c in checks.values())
        total_warn = sum(c["warnings"] for c in checks.values())
        ts = datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        changed_domains = [d for d in WATCH_DOMAINS if d in diff.domains]
        vfx_summary = _summarize_vfx_preflight_cache(
            self._vfx_effect_reports,
            analyzer=self._vfx_analyzer,
            tier=self._vfx_tier,
            tier_name=self._vfx_tier_name,
            targeted=targeted_vfx,
        )
        return {
            "schemaVersion": 1,
            "event": event_kind,
            "cycle": self.cycle,
            "timestamp": ts,
            "project": str(self.project_dir),
            "ok": total_err == 0,
            "incremental": incremental,
            "elapsedMs": round(elapsed_ms, 2),
            "trackedFiles": len(self.snapshot),
            "changes": diff.to_dict(),
            "changedDomains": changed_domains,
            "validatedDomains": validated_domains,
            "skippedDomains": skipped_domains,
            "checks": checks,
            "uiThemes": dict(self._ui_themes_summary),
            "vfxPreflight": vfx_summary,
            "errorCount": total_err,
            "warningCount": total_warn,
            "diagnostics": all_diags,
        }

    def step(self) -> dict[str, Any] | None:
        """Poll the project once; returns a structured event on initial pass or settled file changes, else None."""
        t0 = time.perf_counter()
        if not self.project_dir.is_dir():
            raise DevWatchError("missing_project_dir", f"Project directory no longer exists: {self.project_dir}")
        next_snapshot = capture_project_snapshot(
            self.project_dir,
            previous=(self._pending_snapshot if self._pending_snapshot is not None else (self.snapshot or None)),
        )

        if self.cycle == 0:
            self.cycle = 1
            self.snapshot = next_snapshot
            self._pending_snapshot = None
            self._pending_since = None
            targeted_vfx = self._run_full_validation()
            elapsed_ms = (time.perf_counter() - t0) * 1000.0
            initial_diff = SnapshotDiff(added=(), modified=(), removed=(), domains=WATCH_DOMAINS)
            return self._build_event(
                event_kind="initial_check",
                diff=initial_diff,
                validated_domains=list(WATCH_DOMAINS),
                skipped_domains=[],
                incremental=False,
                elapsed_ms=elapsed_ms,
                targeted_vfx=targeted_vfx,
            )

        if self.debounce_seconds > 0.0:
            now = float(self._clock_fn())
            if self._pending_snapshot is None:
                if not diff_snapshots(self.snapshot, next_snapshot).has_changes:
                    return None
                self._pending_snapshot = next_snapshot
                self._pending_since = now
                return None
            if diff_snapshots(self._pending_snapshot, next_snapshot).has_changes:
                # More edits arrived while debouncing; reset quiet window.
                self._pending_snapshot = next_snapshot
                self._pending_since = now
                return None
            if self._pending_since is not None and (now - self._pending_since) < self.debounce_seconds:
                return None
            settled_snapshot = self._pending_snapshot
            self._pending_snapshot = None
            self._pending_since = None
            diff = diff_snapshots(self.snapshot, settled_snapshot)
            if not diff.has_changes:
                return None
            next_snapshot = settled_snapshot
        else:
            diff = diff_snapshots(self.snapshot, next_snapshot)
            if not diff.has_changes:
                return None

        self.cycle += 1
        self.snapshot = next_snapshot
        changed_set = set(diff.domains)

        # If manifest changed, or manifest is currently invalid, do a full check.
        cfg = self._load_cfg_if_valid()
        if "manifest" in changed_set or cfg is None:
            targeted_vfx = self._run_full_validation()
            elapsed_ms = (time.perf_counter() - t0) * 1000.0
            return self._build_event(
                event_kind="change_check",
                diff=diff,
                validated_domains=list(WATCH_DOMAINS),
                skipped_domains=[],
                incremental=False,
                elapsed_ms=elapsed_ms,
                targeted_vfx=targeted_vfx,
            )

        # Incremental domain re-validation for only impacted domains.
        to_validate: set[str] = set(changed_set)
        if diff.added or diff.removed:
            referenced = _collect_manifest_referenced_paths(cfg)
            if any(rel in referenced for rel in (diff.added + diff.removed)):
                to_validate.add("paths")
        if "paths" in to_validate:
            to_validate.add("vfx")  # Atlas/PNG edits can affect Schema-1 VFX texture bindings.

        targeted_vfx = []
        if "paths" in to_validate:
            full_chk = run_project_check(
                self.project_dir,
                runner=None,
                effect_compiler=None,
                env=self.env,
            )
            self._domain_diags["paths"] = [d for d in full_chk["diagnostics"] if d.get("category") == "paths"]
        if "script" in to_validate:
            self._domain_diags["script"] = _validate_script_domain(self.project_dir, cfg, runner=self.runner)
        if "ui" in to_validate:
            ui_diags, ui_themes = _validate_ui_domain(self.project_dir, cfg)
            self._domain_diags["ui"] = ui_diags
            self._ui_themes_summary = ui_themes
        if "locales" in to_validate:
            self._domain_diags["locales"] = _validate_locales_domain(self.project_dir, cfg)
        if "vfx" in to_validate:
            if "paths" in to_validate:
                targeted_vfx = self._run_full_vfx_preflight()
            else:
                targeted_vfx = self._run_targeted_vfx_preflight(diff)

        validated_list = [d for d in WATCH_DOMAINS if d in to_validate]
        skipped_list = [d for d in WATCH_DOMAINS if d not in to_validate]
        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        return self._build_event(
            event_kind="change_check",
            diff=diff,
            validated_domains=validated_list,
            skipped_domains=skipped_list,
            incremental=True,
            elapsed_ms=elapsed_ms,
            targeted_vfx=targeted_vfx,
        )


def format_watch_event(event: dict[str, Any]) -> str:
    """Format a watch cycle event into a concise human-readable block."""
    mode = "incremental" if event["incremental"] else "full"
    verdict = "PASS" if event["ok"] else "FAIL"
    lines = [
        f"[dev #{event['cycle']} {event['timestamp']}] {event['event']} ({mode}, {event['elapsedMs']:.1f}ms) -> "
        f"{verdict} ({event['errorCount']} errors, {event['warningCount']} warnings)"
    ]
    ch = event["changes"]
    if event["event"] == "change_check":
        parts: list[str] = []
        if ch["added"]:
            parts.append(f"+{len(ch['added'])} added ({', '.join(ch['added'])})")
        if ch["modified"]:
            parts.append(f"~{len(ch['modified'])} modified ({', '.join(ch['modified'])})")
        if ch["removed"]:
            parts.append(f"-{len(ch['removed'])} removed ({', '.join(ch['removed'])})")
        lines.append(f"  Changes: {'; '.join(parts)}")
        lines.append(f"  Changed domains: {', '.join(event.get('changedDomains', ch['domains'])) or 'none'}")
        lines.append(f"  Validated: {', '.join(event['validatedDomains'])} (skipped: {', '.join(event['skippedDomains']) or 'none'})")
    else:
        lines.append(f"  Project: {event['project']} ({event['trackedFiles']} tracked files)")

    status_bits = []
    for dom in WATCH_DOMAINS:
        info = event["checks"][dom]
        badge = "OK" if info["ok"] else f"ERR:{info['errors']}"
        status_bits.append(f"{dom}={badge}")
    lines.append("  Domains: " + " | ".join(status_bits))

    ui_themes = event.get("uiThemes")
    if isinstance(ui_themes, dict) and ui_themes.get("present"):
        t_badge = "PASS" if ui_themes.get("ok") else "FAIL"
        t_ids = ", ".join(ui_themes.get("themeIds", [])) or "none"
        lines.append(
            f"  UI themes: {t_badge} (default={ui_themes.get('defaultTheme') or 'none'}, "
            f"themes=[{t_ids}], tokens={ui_themes.get('tokenCount', 0)})"
        )

    vfx_pf = event.get("vfxPreflight")
    if isinstance(vfx_pf, dict) and (vfx_pf.get("effectCount", 0) > 0 or vfx_pf.get("targeted")):
        v_badge = "PASS" if vfx_pf.get("ok") else "FAIL"
        tot = vfx_pf.get("totals", {})
        mem = tot.get("estimatedPeakMemoryBytes", {})
        targeted_str = ", ".join(vfx_pf.get("targeted", []))
        detail = (
            f"{vfx_pf.get('passedCount', 0)}/{vfx_pf.get('effectCount', 0)} effects, "
            f"emitters={tot.get('emitterCount', 0)}, slots={tot.get('maxLiveSlots', 0)}, "
            f"cpuBytes={mem.get('cpu', 0)}"
        )
        if vfx_pf.get("cycleCount", 0) > 0:
            detail += f", cycles={vfx_pf['cycleCount']}"
        if targeted_str:
            detail += f"; targeted={targeted_str}"
        lines.append(f"  VFX preflight: {v_badge} ({detail})")

    for diag in event["diagnostics"]:
        loc = diag["file"]
        if diag.get("line") is not None:
            loc += f":{diag['line']}"
            if diag.get("column") is not None:
                loc += f":{diag['column']}"
        lines.append(f"  {loc}: {diag['severity']} [{diag['code']}] {diag['message']}")
    return "\n".join(lines)


def run_dev_watch(
    project_dir: Path,
    *,
    interval: float = 0.5,
    debounce: float = 0.0,
    once: bool = False,
    as_json: bool = False,
    runner: Path | None = None,
    effect_compiler: Path | None = None,
    env: dict[str, str] | None = None,
    sleep_fn: Callable[[float], None] = time.sleep,
    clock_fn: Callable[[], float] = time.monotonic,
    max_polls: int | None = None,
) -> int:
    """Run the incremental project watcher; exits cleanly on --once, max_polls, or Ctrl+C."""
    if not _is_finite_number(interval) or float(interval) < MIN_WATCH_INTERVAL_SECONDS:
        raise DevWatchError(
            "invalid_interval",
            f"--interval must be a finite number >= {MIN_WATCH_INTERVAL_SECONDS}s to prevent busy-looping, got {interval!r}",
        )
    if not _is_finite_number(debounce) or float(debounce) < 0.0:
        raise DevWatchError("invalid_debounce", f"--debounce must be a non-negative finite number, got {debounce!r}")
    if max_polls is not None and (not _is_int_strict(max_polls) or max_polls < 0):
        raise DevWatchError("invalid_max_polls", f"max_polls must be a non-negative integer, got {max_polls!r}")

    session = DevWatchSession(
        project_dir,
        runner=runner,
        effect_compiler=effect_compiler,
        env=env,
        debounce_seconds=float(debounce),
        clock_fn=clock_fn,
    )

    def _emit(ev: dict[str, Any]) -> None:
        if as_json:
            print(json.dumps(ev, sort_keys=True), flush=True)
        else:
            print(format_watch_event(ev), flush=True)

    first = session.step()
    assert first is not None
    _emit(first)
    if once:
        return 0 if first["ok"] else 1

    if not as_json:
        print(f"Watching {session.project_dir} every {float(interval):.2f}s (Ctrl+C to stop)...", flush=True)

    polls = 0
    try:
        while max_polls is None or polls < max_polls:
            sleep_fn(float(interval))
            polls += 1
            ev = session.step()
            if ev is not None:
                _emit(ev)
    except KeyboardInterrupt:
        if not as_json:
            print("\nStopped NovaEngine dev watch.", flush=True)
        return 0
    return 0
