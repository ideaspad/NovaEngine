"""PKG-02/04, EXPORT-01..08: 9-stage offline build pipeline with staging, atomic publish & redacted logs."""
from __future__ import annotations

import csv
from contextlib import ExitStack, suppress
import datetime
import io
from concurrent.futures import ThreadPoolExecutor
import importlib.util
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from typing import Any
import zlib

try:
    import brotli as _brotli_mod  # type: ignore[import-not-found]
except ModuleNotFoundError:
    _brotli_mod = None

from .action_map import (
    check_input_templates,
    compile_project_map,
    export_project_input_config,
    project_input_code,
    validate_project_map,
)
from .atlas_tiles import parse_atlas_tiles
from .baker_bridge import (
    BakerBridgeError,
    cook_presentation_catalog_with_nova_baker,
    cook_project_bundle_with_nova_baker,
    resolve_effect_compiler,
)
from .crypto import ed25519_public_key, ed25519_sign, sha256_hex
from .enhanced_profile import EnhancedProfileError, resolve_presentation_profile
from .spine_admission import admitted_checkout, official_spine_required, require_web_spine_catalog
from .locale_graph import (
    FIXED_LOCALES,
    audit_locale_tables,
    locale_assets,
    parse_locale_csv,
    resolve_locale_graph,
)
from .manifest import canonical_json_bytes, compute_separate_digests, validate_manifest
from .path_safety import PathTraversalError, safe_join, validate_identifier
from .prewarm import (
    ShaderPackageError,
    build_default_builtin_prewarm_v2,
    canonical_json_v2_bytes,
    extract_project_material_bindings,
    validate_project_shader_passes_package,
    validate_pso_prewarm_v2,
    validate_shader_passes_config,
)
from .prewarm_v2 import read_builtin_passes
from .profiles import (
    FEATURE_PROFILES,
    check_project_target,
    resolve_target_policy,
    ResolveError,
    check_retired_profile,
    resolve_feature_profile,
    validate_project_runtime_ui,
    validate_runtime_config,
    validate_ui_config,
)
from .templates_engine import render_template_dir

STAGES = (
    "01_validate_config",
    "02_resolve_profile",
    "03_freeze_ids",
    "04_cook_assets",
    "05_plan_generate",
    "06_compile_link",
    "07_assemble_sign",
    "08_validate_artifacts",
    "09_smoke_report",
)

WEB_SCRIPT_PROFILES = ("interpreter", "nano-aot")
RETIRED_ANIM_FIELDS = ("animJson", "animClip", "animation")


def _check_retired_animation_fields(project_cfg: dict[str, Any]) -> None:
    """Reject retired ADR-0020 animation fields in nova.project.json with a field-level migration hint."""
    r2d = project_cfg.get("runtime2d")
    r2d_dict = r2d if isinstance(r2d, dict) else {}
    for container_prefix, container in (("", project_cfg), ("runtime2d.", r2d_dict)):
        for field in RETIRED_ANIM_FIELDS:
            if field in container and container[field] is not None:
                qualified = f"{container_prefix}{field}"
                if field == "animJson":
                    msg = "animJson retired under ADR-0020; migrate animation markers to fixed-step script events"
                else:
                    msg = (
                        f"{qualified} retired under ADR-0020 "
                        "(animJson retired under ADR-0020; migrate animation markers to fixed-step script events)"
                    )
                raise PipelineError(
                    "01_validate_config",
                    "retired_field_adr0020",
                    msg,
                    {
                        "field": qualified,
                        "adr": "ADR-0020",
                        "migration": "migrate animation markers to fixed-step script events",
                    },
                )

_NON_AUTH_KEY_BODY = (
    r"(?:private[_-]?key|signing[_-]?(?:key|seed)|secret[_-]?key|"
    r"client[_-]?secret|app[_-]?secret|access[_-]?token|refresh[_-]?token|"
    r"session[_-]?(?:token|key)|id[_-]?token|api[_-]?key|apikey|x-api-key|"
    r"seed[_-]?hex|seedhex|passwd|password|secret|token|set-cookie|cookie)"
)
_SENSITIVE_KEY_BODY = rf"(?:authorization|{_NON_AUTH_KEY_BODY})"
_SENSITIVE_KEY_EXACT_RE = re.compile(rf"(?i)^{_SENSITIVE_KEY_BODY}$")
_AUTH_SCHEME_RE = re.compile(r"(?i)^(bearer|basic|token|digest|apikey|api-key|oauth)\s+(.+)$")

_PEM_BLOCK_RE = re.compile(
    r"-----BEGIN [A-Z0-9 ]*PRIVATE KEY-----[\s\S]*?-----END [A-Z0-9 ]*PRIVATE KEY-----"
)
_JSON_SENSITIVE_KV_RE = re.compile(
    rf'(?i)("{_SENSITIVE_KEY_BODY}"\s*:\s*")((?:[^"\\]|\\.)*)(")'
)
_BEARER_TOKEN_RE = re.compile(r"(?i)\b(bearer)\s+[A-Za-z0-9._~+/=-]+")
_AUTH_HEADER_RE = re.compile(
    r'(?i)\b(authorization)(\s*[:=]\s*)'
    r'(?:(basic|token|digest|apikey|api-key|oauth)\s+)?'
    r'(?!(?:bearer|basic|token|digest|apikey|api-key|oauth)\s+\[REDACTED\]|\[REDACTED\])'
    r'([^\s"\',}\];\\]+)'
)
_KV_QUOTED_RE = re.compile(
    rf'(?i)\b({_NON_AUTH_KEY_BODY})(\s*[:=]\s*)(["\'])((?:[^"\'\\]|\\.)*)\3'
)
_KV_JSON_ESCAPED_QUOTED_RE = re.compile(
    rf'(?i)\b({_NON_AUTH_KEY_BODY})(\s*[:=]\s*)\\"((?:[^"\\]|\\.)*)\\"'
)
_KV_UNQUOTED_RE = re.compile(
    rf'(?i)\b({_NON_AUTH_KEY_BODY})(\s*[:=]\s*)(?!\[REDACTED\])([^\s"\',}}\];\\]+)'
)
_WIN_USER_PATH_RE = re.compile(r'(?i)[A-Z]:(?:\\{1,2}|/)Users(?:\\{1,2}|/)[^/\\\s"\',}\];]+')
_POSIX_USER_PATH_RE = re.compile(r'(?:/Users|/home)/[^/\s"\',}\];]+')

SECRET_PATTERNS = (
    _PEM_BLOCK_RE,
    _JSON_SENSITIVE_KV_RE,
    _BEARER_TOKEN_RE,
    _AUTH_HEADER_RE,
    _KV_QUOTED_RE,
    _KV_JSON_ESCAPED_QUOTED_RE,
    _KV_UNQUOTED_RE,
)

_GODOT_LICENSE_FILE = "engine/foundation/upstream/LICENSE-Godot.txt"
_GODOT_LICENSE_BYTES = (Path(__file__).resolve().parents[3] / _GODOT_LICENSE_FILE).read_bytes()
if sha256_hex(_GODOT_LICENSE_BYTES.replace(b"\r\n", b"\n")) != "b0435e3b3e4e55238f05f4b306f30524a1b2e20147810d436eaa554fa6855c80":
    raise RuntimeError("Unexpected Godot Foundation license content")

NOVA_FOUNDATION_LICENSE: dict[str, Any] = {
    "name": "nova_foundation",
    "license": "MIT (Godot Engine)",
    "origin": "in-repo",
    "licenseFile": _GODOT_LICENSE_FILE,
    "licenseSha256": sha256_hex(_GODOT_LICENSE_BYTES),
    "upstream": "Godot Engine 4.5.1-stable (f62fdbde15035c5576dad93e586201f4d41ef0cb)",
}

_MODULE_THIRD_PARTY_LICENSES: tuple[tuple[tuple[str, ...], dict[str, Any]], ...] = (
    (
        (
            "dascript_aot_nano",
            "dascript_interpreter",
            "dascript_frontend",
            "dascript_serialized_reader",
            "dascript_jit",
        ),
        {
            "name": "daScript",
            "license": "BSD-3-Clause",
            "origin": "third-party",
            "upstream": "Gaijin Games Kft. daScript 0.6.6 (886801f9d006a878deb83de86f73f02545459338)",
        },
    ),
    (
        ("ui_rmlui", "ui_rmlui_nofreetype"),
        {
            "name": "RmlUi",
            "license": "MIT",
            "origin": "third-party",
            "upstream": "RmlUi 6.1 (58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad)",
        },
    ),
)


class PipelineError(Exception):
    def __init__(self, stage: str, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(f"[{stage}] {code}: {message}")
        self.stage = stage
        self.code = code
        self.message = message
        self.details = details or {}


def _redact_json_kv_match(match: re.Match[str]) -> str:
    prefix, value, suffix = match.group(1), match.group(2), match.group(3)
    scheme_match = _AUTH_SCHEME_RE.match(value.strip())
    if scheme_match:
        return f"{prefix}{scheme_match.group(1)} [REDACTED]{suffix}"
    return f"{prefix}[REDACTED]{suffix}"


def _redact_auth_header_match(match: re.Match[str]) -> str:
    key, sep, scheme = match.group(1), match.group(2), match.group(3)
    if scheme:
        return f"{key}{sep}{scheme} [REDACTED]"
    return f"{key}{sep}[REDACTED]"


def redact_secrets(text: str, extra_secrets: list[str] | None = None) -> str:
    """Redact credentials, Bearer/Authorization headers, key-value secrets, and user paths without breaking JSON."""
    result = _PEM_BLOCK_RE.sub("[REDACTED_PRIVATE_KEY]", text)
    result = _JSON_SENSITIVE_KV_RE.sub(_redact_json_kv_match, result)
    result = _BEARER_TOKEN_RE.sub(r"\1 [REDACTED]", result)
    result = _AUTH_HEADER_RE.sub(_redact_auth_header_match, result)
    result = _KV_QUOTED_RE.sub(r"\1\2\3[REDACTED]\3", result)
    result = _KV_JSON_ESCAPED_QUOTED_RE.sub(r'\1\2\"[REDACTED]\"', result)
    result = _KV_UNQUOTED_RE.sub(r"\1\2[REDACTED]", result)
    result = _WIN_USER_PATH_RE.sub("[REDACTED_USER_DIR]", result)
    result = _POSIX_USER_PATH_RE.sub("[REDACTED_USER_DIR]", result)
    for secret in extra_secrets or ():
        if secret and len(secret) >= 8:
            result = re.sub(re.escape(secret), "[REDACTED]", result, flags=re.IGNORECASE)
    return result


def redact_structure(value: Any, extra_secrets: list[str] | None = None) -> Any:
    """Recursively redact sensitive keys and string leaf values prior to JSON serialization."""
    if isinstance(value, dict):
        cleaned: dict[Any, Any] = {}
        for k, v in value.items():
            if isinstance(k, str) and _SENSITIVE_KEY_EXACT_RE.match(k):
                if isinstance(v, str):
                    scheme_match = _AUTH_SCHEME_RE.match(v.strip())
                    cleaned[k] = f"{scheme_match.group(1)} [REDACTED]" if scheme_match else "[REDACTED]"
                else:
                    cleaned[k] = "[REDACTED]"
            else:
                cleaned[k] = redact_structure(v, extra_secrets)
        return cleaned
    if isinstance(value, list):
        return [redact_structure(item, extra_secrets) for item in value]
    if isinstance(value, tuple):
        return [redact_structure(item, extra_secrets) for item in value]
    if isinstance(value, str):
        return redact_secrets(value, extra_secrets)
    return value


def _build_third_party_licenses(project_cfg: dict[str, Any], enabled_modules: list[str]) -> list[dict[str, Any]]:
    """Build accurate third-party license manifest entries for nova_foundation and enabled modules."""
    raw_entries = project_cfg.get("thirdPartyLicenses")
    entries: list[dict[str, Any]] = []
    seen_names: set[str] = set()

    if raw_entries is None:
        if "foundation" in enabled_modules:
            entries.append(dict(NOVA_FOUNDATION_LICENSE))
            seen_names.add("nova_foundation")
    else:
        for item in raw_entries:
            entry = dict(item)
            name = str(entry.get("name", ""))
            low_name = name.lower()
            if low_name == "nova_foundation":
                lic_val = str(entry.get("license", ""))
                # Preserve explicit MISSING/UNKNOWN/empty for negative license-gate tests,
                # while correcting the legacy Apache-2.0 mislabel to MIT (Godot Engine).
                if lic_val and lic_val not in ("UNKNOWN", "MISSING"):
                    if lic_val == "Apache-2.0":
                        entry["license"] = NOVA_FOUNDATION_LICENSE["license"]
                    entry.setdefault("origin", NOVA_FOUNDATION_LICENSE["origin"])
                    entry.setdefault("licenseFile", NOVA_FOUNDATION_LICENSE["licenseFile"])
                    entry.setdefault("licenseSha256", NOVA_FOUNDATION_LICENSE["licenseSha256"])
                    entry.setdefault("upstream", NOVA_FOUNDATION_LICENSE["upstream"])
            entries.append(entry)
            if low_name:
                seen_names.add(low_name)
        if "foundation" in enabled_modules and "nova_foundation" not in seen_names:
            entries.insert(0, dict(NOVA_FOUNDATION_LICENSE))
            seen_names.add("nova_foundation")

    enabled_set = set(enabled_modules)
    for mod_names, license_meta in _MODULE_THIRD_PARTY_LICENSES:
        if any(m in enabled_set for m in mod_names):
            meta_name = str(license_meta["name"]).lower()
            if meta_name not in seen_names:
                entries.append(dict(license_meta))
                seen_names.add(meta_name)

    return entries


def _run_tool_argv(argv: list[str], *, cwd: Path, env: dict[str, str], timeout: int = 120) -> tuple[int, str]:
    """Parameterized subprocess execution ONLY (shell=False strictly enforced)."""
    completed = subprocess.run(
        argv,
        cwd=str(cwd),
        env=env,
        shell=False,
        stdin=subprocess.DEVNULL,
        timeout=timeout,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        check=False,
    )
    return completed.returncode, completed.stdout.decode("utf-8", errors="replace")


def _default_toolchain_env(extra_paths: list[str] | None = None) -> dict[str, str]:
    mirror = os.environ.get("NOVA_TOOLCHAIN_ROOT")
    root = Path(mirror or "F:/")
    candidates = [Path(path) for path in extra_paths or []]
    candidates.extend(root / name for name in (
        "ninja-win",
        "emsdk/install/emscripten", "emsdk/install/bin",
        "emsdk/upstream/emscripten", "emsdk/upstream/bin",
    ))
    if mirror and (root / "ninja.exe").is_file():
        candidates.append(root)
    path_parts = [path.as_posix() for path in candidates if path.is_dir()]
    existing = os.environ.get("PATH", "")
    full_path = os.pathsep.join([*path_parts, existing]) if path_parts else existing
    return dict(os.environ, PATH=full_path, PYTHONDONTWRITEBYTECODE="1")


def _compile_shader_passes(
    project_dir: Path, work: Path, target: str, backend: str, build_id: str,
    passes: list[dict[str, Any]], env: dict[str, str], metal_versions: dict[str, int],
) -> tuple[dict[str, Any], dict[str, bytes]]:
    """Use the G06 compiler in isolation and independently validate its entire output before staging."""
    engine = Path(__file__).resolve().parents[3]
    builtin_root = engine / "engine/runtime_2d/shaders"
    work.mkdir()
    request = work / "project_passes.json"
    request.write_bytes(canonical_json_v2_bytes({"shaderPasses": passes}))
    command = [
        sys.executable, "-B", str(engine / "tools/shader_compiler/compile.py"),
        "--output", str(work), "build-v2", "--target", target, "--backend", backend,
        "--build-id", build_id, "--builtin-root", str(builtin_root),
        "--builtin-passes", str(builtin_root / "builtin_shader_passes.json"),
        "--project-root", str(project_dir), "--project-passes", str(request),
    ]
    try:
        rc, detail = _run_tool_argv(command, cwd=work, env=env, timeout=900)
        if rc:
            err_code = "shader_artifact"
            # Preserve structured G06 schema/program/pipeline/target/coverage codes when present
            # (ShaderError formats as "<source>:<line>:<col>: [<code>] <message>").
            m_code = re.search(r"\[(shader_(?:schema|target|program|pipeline|coverage))\]", detail)
            if m_code:
                err_code = m_code.group(1)
            raise ShaderPackageError(
                err_code,
                f"G06 shader compilation failed: {redact_secrets(detail[-2000:])}",
                target=target,
                backend_type=backend,
                build_id=build_id,
            )
        rel = f"shaders/{target}/{backend}/pso_prewarm.json"
        package = validate_pso_prewarm_v2(
            safe_join(work, rel).read_bytes(), package_root=work,
            expected_target=target, expected_backend=backend, expected_build_id=build_id,
            manifest_rel_path=rel, **metal_versions,
        )
        # Recompute the exact orientation/slot/tier expansion from the requested sources.
        stages = {stage["variantKey"]: stage for stage in package["stages"]}
        programs = {row["programKey"]: row for row in package["programs"]}
        pipelines = {row["pipelineKey"]: row for row in package["pipelines"]}
        expected = set()
        for origin, rows in (("builtin", read_builtin_passes()), ("project", passes)):
            for row in rows:
                for direction in row["orientations"]:
                    for slots in row["slotCounts"]:
                        for tier, scene in row["usage"]:
                            expected.add((origin, row["materialId"], row["passId"], scene, tier, slots, direction))
        actual = set()
        for use in package["uses"]:
            program = programs[pipelines[use[-1]]["programKey"]]
            actual.add((*use[:-1], stages[program["vs"]]["outputOrientation"]))
        if actual != expected:
            raise ShaderPackageError("shader_coverage", "Compiled shader uses differ from builtin or project declarations")
        if passes:
            validate_project_shader_passes_package(
                package, passes, target=target, backend_type=backend, build_id=build_id,
            )
        paths = {stage["bundlePath"] for stage in package["stages"]}
        return package, {name: safe_join(work, name).read_bytes() for name in paths}
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise ShaderPackageError("shader_artifact", f"G06 shader package unavailable: {exc}") from exc


def _probe_compiler_version(tool_name: str, env: dict[str, str], cwd: Path) -> str:
    resolved = shutil.which(tool_name, path=env.get("PATH", ""))
    if not resolved:
        return "missing"
    argv = [resolved, "--version"]
    if resolved.lower().endswith((".bat", ".cmd")):
        argv = ["cmd", "/c", *argv]
    try:
        rc, out = _run_tool_argv(argv, cwd=cwd, env=env, timeout=20)
    except (subprocess.TimeoutExpired, OSError):
        return "error"
    if rc != 0:
        return "error"
    first_line = out.strip().splitlines()[0] if out.strip() else "unknown"
    return first_line


def _reject_duplicate_json_keys(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
    obj: dict[str, Any] = {}
    for k, v in pairs:
        if k in obj:
            raise ValueError(f"duplicate JSON key '{k}'")
        obj[k] = v
    return obj


def _load_project_config(project_dir: Path) -> dict[str, Any]:
    cfg_path = project_dir / "nova.project.json"
    if not cfg_path.is_file():
        raise PipelineError("01_validate_config", "missing_project_config", f"Missing {cfg_path}")
    try:
        raw = json.loads(cfg_path.read_text(encoding="utf-8"), object_pairs_hook=_reject_duplicate_json_keys)
    except (UnicodeDecodeError, json.JSONDecodeError, ValueError) as exc:
        raise PipelineError(
            "01_validate_config",
            "invalid_project_config",
            f"Malformed nova.project.json: {exc}",
            {"path": str(cfg_path)},
        ) from exc
    if not isinstance(raw, dict):
        raise PipelineError(
            "01_validate_config",
            "invalid_project_config",
            "nova.project.json root must be a JSON object",
            {"path": str(cfg_path)},
        )
    return raw


_EXPORT_SCHEMA_MODULE: Any | None = None


def _load_export_schema_module() -> Any:
    """Load tools/binding_generator/export_schema.py for C19-01 canonical digest & compatibility gate."""
    global _EXPORT_SCHEMA_MODULE
    if _EXPORT_SCHEMA_MODULE is not None:
        return _EXPORT_SCHEMA_MODULE
    repo_root = Path(__file__).resolve().parents[3]
    mod_path = repo_root / "tools/binding_generator/export_schema.py"
    if not mod_path.is_file():
        raise PipelineError(
            "03_freeze_ids",
            "missing_export_schema_tool",
            f"Missing C19-01 schema tool: {mod_path}",
        )
    spec = importlib.util.spec_from_file_location("_nova_export_schema", str(mod_path))
    if spec is None or spec.loader is None:
        raise PipelineError("03_freeze_ids", "missing_export_schema_tool", f"Cannot load {mod_path}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    _EXPORT_SCHEMA_MODULE = mod
    return mod


def _resolve_api_schema_and_gate(
    project_cfg: dict[str, Any],
    project_dir: Path,
    validated_dep_paths: dict[str, Path],
    baseline_api_schema_path: Path | None = None,
) -> tuple[str, dict[str, Any]]:
    """Canonicalize project api_schema, compute apiSchemaSha256, and enforce baseline compatibility (C19-01)."""
    export_schema = _load_export_schema_module()
    default_schema: dict[str, Any] = {
        "schemaVersion": 1,
        "abi": {"major": 1, "minor": 0},
        "enums": [],
        "types": [],
    }
    raw_candidate: Any = default_schema
    if "apiSchema" in project_cfg and project_cfg["apiSchema"] is not None:
        raw_candidate = project_cfg["apiSchema"]
    elif "apiSchemaPath" in project_cfg and project_cfg["apiSchemaPath"] is not None:
        rel = project_cfg["apiSchemaPath"]
        if not isinstance(rel, str) or rel not in validated_dep_paths:
            raise PipelineError(
                "03_freeze_ids",
                "invalid_api_schema",
                f"apiSchemaPath '{rel}' must be listed in requiredProjectFiles",
                {"field": "apiSchemaPath"},
            )
        try:
            raw_candidate = json.loads(validated_dep_paths[rel].read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise PipelineError(
                "03_freeze_ids", "invalid_api_schema", f"Malformed apiSchemaPath '{rel}': {exc}"
            ) from exc

    try:
        canonical_candidate = export_schema.canonicalize(raw_candidate)
        canonical_text = export_schema.canonical_json(canonical_candidate)
        api_schema_sha256 = export_schema.canonical_digest(canonical_text)
    except export_schema.SchemaError as exc:
        raise PipelineError("03_freeze_ids", "invalid_api_schema", f"Invalid api_schema: {exc}") from exc

    raw_baseline: Any | None = None
    if baseline_api_schema_path is not None:
        try:
            raw_baseline = json.loads(Path(baseline_api_schema_path).read_text(encoding="utf-8"))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise PipelineError(
                "03_freeze_ids",
                "invalid_baseline_api_schema",
                f"Cannot read baseline api_schema '{baseline_api_schema_path}': {exc}",
            ) from exc
    elif "baselineApiSchema" in project_cfg and project_cfg["baselineApiSchema"] is not None:
        raw_baseline = project_cfg["baselineApiSchema"]
    elif "baselineApiSchemaPath" in project_cfg and project_cfg["baselineApiSchemaPath"] is not None:
        base_rel = project_cfg["baselineApiSchemaPath"]
        if not isinstance(base_rel, str) or not base_rel.strip():
            raise PipelineError("03_freeze_ids", "invalid_baseline_api_schema", "baselineApiSchemaPath must be a non-empty string")
        try:
            base_path = safe_join(project_dir, base_rel, label="baselineApiSchemaPath")
            raw_baseline = json.loads(base_path.read_text(encoding="utf-8"))
        except (PathTraversalError, OSError, UnicodeDecodeError, json.JSONDecodeError) as exc:
            raise PipelineError(
                "03_freeze_ids",
                "invalid_baseline_api_schema",
                f"Cannot read baselineApiSchemaPath '{base_rel}': {exc}",
            ) from exc

    if raw_baseline is not None:
        try:
            compat_errors = export_schema.check_schema_compatibility(raw_baseline, canonical_candidate)
        except export_schema.SchemaError as exc:
            raise PipelineError(
                "03_freeze_ids", "invalid_baseline_api_schema", f"Invalid baseline api_schema: {exc}"
            ) from exc
        if compat_errors:
            raise PipelineError(
                "03_freeze_ids",
                "api_schema_incompatible",
                f"Candidate api_schema breaks baseline compatibility: {compat_errors[0]}",
                {"firstError": compat_errors[0], "errors": compat_errors},
            )

    return api_schema_sha256, canonical_candidate


_MAX_SCRIPT_FIELDS = 16
_MAX_SCRIPT_TOMBSTONES = 32
_UINT64_MAX = (1 << 64) - 1
_INT64_MIN = -(1 << 63)
_INT64_MAX = (1 << 63) - 1
_SCRIPT_FIELD_FLAG_BITS: dict[str, int] = {
    "Readable": 1 << 0,
    "Writable": 1 << 1,
    "Export": 1 << 2,
    "Observe": 1 << 3,
    "Transient": 1 << 4,
    "Save": 1 << 5,
}


def _format_cpp_int64(value: int) -> str:
    if value == _INT64_MIN:
        return "(-9223372036854775807LL - 1LL)"
    return f"{value}LL"


def extract_runtime2d_script_field_schema(
    project_cfg: dict[str, Any],
    canonical_api_schema: dict[str, Any],
    api_schema_sha256: str,
) -> dict[str, Any]:
    """Extract and validate frozen ScriptFieldSchemaDesc metadata from canonical api_schema (P1-04 / C19-01)."""
    types = canonical_api_schema.get("types", [])
    if not isinstance(types, list) or not types:
        return {
            "hasSchema": False,
            "apiSchemaSha256": api_schema_sha256,
            "typeGuid": 0,
            "typeName": "",
            "fields": [],
            "tombstoneFieldIds": [],
        }

    r2d_cfg = project_cfg.get("runtime2d")
    r2d_dict = r2d_cfg if isinstance(r2d_cfg, dict) else {}
    target_selector = project_cfg.get("scriptFieldSchemaType")
    if target_selector is None:
        target_selector = r2d_dict.get("scriptFieldSchemaType")

    selected: dict[str, Any] | None = None
    if target_selector is not None:
        sel_str = str(target_selector).strip()
        for t in types:
            if t.get("name") == sel_str or str(t.get("guid")) == sel_str:
                selected = t
                break
        if selected is None:
            raise PipelineError(
                "03_freeze_ids",
                "invalid_api_schema",
                f"scriptFieldSchemaType '{sel_str}' not found in apiSchema.types",
                {"scriptFieldSchemaType": sel_str},
            )
    else:
        selected = types[0]

    type_guid = int(selected["guid"])
    if type_guid <= 0 or type_guid > _UINT64_MAX:
        raise PipelineError(
            "03_freeze_ids",
            "invalid_api_schema",
            f"apiSchema type '{selected.get('name')}' guid must be uint64 > 0",
        )

    raw_props = selected.get("properties", [])
    raw_tombs = selected.get("tombstoneFieldIds", [])
    if len(raw_props) > _MAX_SCRIPT_FIELDS:
        raise PipelineError(
            "03_freeze_ids",
            "invalid_api_schema",
            f"apiSchema type '{selected.get('name')}' exceeds {_MAX_SCRIPT_FIELDS}-field runtime2d limit ({len(raw_props)})",
        )
    if len(raw_tombs) > _MAX_SCRIPT_TOMBSTONES:
        raise PipelineError(
            "03_freeze_ids",
            "invalid_api_schema",
            f"apiSchema type '{selected.get('name')}' exceeds {_MAX_SCRIPT_TOMBSTONES} tombstone limit ({len(raw_tombs)})",
        )

    tombstones: list[int] = []
    for raw_tb in raw_tombs:
        tb_id = int(raw_tb)
        if tb_id <= 0 or tb_id > _UINT64_MAX:
            raise PipelineError(
                "03_freeze_ids",
                "invalid_api_schema",
                f"tombstoneFieldId '{raw_tb}' must be uint64 > 0",
            )
        tombstones.append(tb_id)

    fields: list[dict[str, Any]] = []
    for prop in raw_props:
        fid = int(prop["stableFieldId"])
        if fid <= 0 or fid > _UINT64_MAX:
            raise PipelineError(
                "03_freeze_ids",
                "invalid_api_schema",
                f"field '{prop.get('name')}' stableFieldId must be uint64 > 0",
            )
        exact_guid = int(prop.get("exactTypeGuid", "0"))
        if exact_guid < 0 or exact_guid > _UINT64_MAX:
            raise PipelineError(
                "03_freeze_ids",
                "invalid_api_schema",
                f"field '{prop.get('name')}' exactTypeGuid out of uint64 range",
            )
        prop_type = str(prop.get("type", ""))
        default_obj = prop.get("defaultValue") or {}
        if prop_type == "Int64":
            default_i64 = int(default_obj.get("value", "0"))
            if default_i64 < _INT64_MIN or default_i64 > _INT64_MAX:
                raise PipelineError(
                    "03_freeze_ids",
                    "invalid_api_schema",
                    f"field '{prop.get('name')}' Int64 defaultValue out of signed 64-bit range",
                )
        elif prop_type == "Bool":
            default_i64 = 1 if bool(default_obj.get("value", False)) else 0
        else:
            raise PipelineError(
                "03_freeze_ids",
                "incompatible_script_field_type",
                f"runtime-2d script field '{selected.get('name')}.{prop.get('name')}' uses unsupported type '{prop_type}' "
                "(only Int64 and Bool map to ScriptFieldKV[16])",
                {"field": prop.get("name"), "type": prop_type, "typeName": selected.get("name")},
            )
        flag_names = list(prop.get("flags", []))
        flag_mask = 0
        for flag_name in flag_names:
            flag_mask |= _SCRIPT_FIELD_FLAG_BITS.get(flag_name, 0)
        fields.append({
            "stableFieldId": fid,
            "name": str(prop.get("name", "")),
            "type": prop_type,
            "exactTypeGuid": exact_guid,
            "defaultValue": default_i64,
            "flags": flag_mask,
            "flagNames": flag_names,
            "readOnly": "Writable" not in flag_names,
        })

    return {
        "hasSchema": True,
        "apiSchemaSha256": api_schema_sha256,
        "typeGuid": type_guid,
        "typeName": str(selected.get("name", "")),
        "fields": fields,
        "tombstoneFieldIds": tombstones,
    }


def build_frozen_field_schema_template_vars(frozen_schema: dict[str, Any]) -> dict[str, str]:
    """Render deterministic C++20 zero-STL initializers for ScriptFieldSchemaDesc template slots."""
    has_schema = bool(frozen_schema.get("hasSchema"))
    if not has_schema:
        return {
            "FROZEN_FIELD_SCHEMA_HAS": "false",
            "FROZEN_FIELD_SCHEMA_TYPE_GUID": "0ULL",
            "FROZEN_FIELD_SCHEMA_FIELD_COUNT": "0u",
            "FROZEN_FIELD_SCHEMA_FIELDS_INIT": "{0ULL, 0ULL, 0LL, 0u}",
            "FROZEN_FIELD_SCHEMA_TOMBSTONE_COUNT": "0u",
            "FROZEN_FIELD_SCHEMA_TOMBSTONES_INIT": "0ULL",
        }
    fields = frozen_schema.get("fields", [])
    tombs = frozen_schema.get("tombstoneFieldIds", [])
    if fields:
        field_inits = ",\n        ".join(
            f"{{{int(f['stableFieldId'])}ULL, {int(f['exactTypeGuid'])}ULL, "
            f"{_format_cpp_int64(int(f['defaultValue']))}, {int(f['flags'])}u}}"
            for f in fields
        )
    else:
        field_inits = "{0ULL, 0ULL, 0LL, 0u}"
    if tombs:
        tomb_inits = ", ".join(f"{int(tid)}ULL" for tid in tombs)
    else:
        tomb_inits = "0ULL"
    return {
        "FROZEN_FIELD_SCHEMA_HAS": "true",
        "FROZEN_FIELD_SCHEMA_TYPE_GUID": f"{int(frozen_schema['typeGuid'])}ULL",
        "FROZEN_FIELD_SCHEMA_FIELD_COUNT": f"{len(fields)}u",
        "FROZEN_FIELD_SCHEMA_FIELDS_INIT": field_inits,
        "FROZEN_FIELD_SCHEMA_TOMBSTONE_COUNT": f"{len(tombs)}u",
        "FROZEN_FIELD_SCHEMA_TOMBSTONES_INIT": tomb_inits,
    }


_PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
_PNG_MAX_DIM = 4096
_PNG_MAX_RGBA8_PIXEL_BYTES = 2048 * 2048 * 4  # 16,777,216 B (matches asset::kDefaultMaxTexturePixelBytes)
_NRG1_HEADER_BYTES = 8  # matches asset::kNrg1HeaderBytes
_PNG_MAX_NRG1_BYTES = _PNG_MAX_RGBA8_PIXEL_BYTES + _NRG1_HEADER_BYTES  # 16,777,224 B (matches asset::kDefaultMaxAssetBytes)
_PNG_MAX_FILE_BYTES = 32 * 1024 * 1024
# Covers worst-case RGBA16 (8 B/px) plus per-row filter bytes across non-interlaced and Adam7 passes
# for any image within _PNG_MAX_NRG1_BYTES and _PNG_MAX_DIM (eliminating DEF-05 filter-byte drift).
_PNG_MAX_INFLATED_BYTES = _PNG_MAX_RGBA8_PIXEL_BYTES * 2 + _PNG_MAX_DIM * 7
_PNG_VALID_DEPTHS: dict[int, tuple[int, ...]] = {
    0: (1, 2, 4, 8, 16),
    2: (8, 16),
    3: (1, 2, 4, 8),
    4: (8, 16),
    6: (8, 16),
}
_PNG_CHANNELS: dict[int, int] = {0: 1, 2: 3, 3: 1, 4: 2, 6: 4}
_ADAM7_X_START = (0, 4, 0, 2, 0, 1, 0)
_ADAM7_Y_START = (0, 0, 4, 0, 2, 0, 1)
_ADAM7_X_STEP = (8, 8, 4, 4, 2, 2, 1)
_ADAM7_Y_STEP = (8, 8, 8, 4, 4, 2, 2)


def _png_scanline_bytes(width: int, color_type: int, bit_depth: int) -> int:
    bits = width * _PNG_CHANNELS[color_type] * bit_depth
    return (bits + 7) // 8


def _paeth_predictor(a: int, b: int, c: int) -> int:
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    if pb <= pc:
        return b
    return c


def _unfilter_png_pass(
    inflated: memoryview,
    offset: int,
    width: int,
    height: int,
    bpp: int,
    row_bytes: int,
    color_type: int,
    bit_depth: int,
    palette_count: int,
    name: str,
) -> int:
    prev = bytearray(row_bytes)
    for _y in range(height):
        flt = inflated[offset]
        offset += 1
        if flt > 4:
            raise PipelineError(
                "04_cook_assets",
                "invalid_runtime2d_assets",
                f"PNG '{name}' has invalid scanline filter type {flt}",
            )
        src = inflated[offset : offset + row_bytes]
        offset += row_bytes
        cur = bytearray(row_bytes)
        if flt == 0:
            cur[:] = src
        elif flt == 1:
            for i in range(row_bytes):
                left = cur[i - bpp] if i >= bpp else 0
                cur[i] = (src[i] + left) & 0xFF
        elif flt == 2:
            for i in range(row_bytes):
                cur[i] = (src[i] + prev[i]) & 0xFF
        elif flt == 3:
            for i in range(row_bytes):
                left = cur[i - bpp] if i >= bpp else 0
                cur[i] = (src[i] + ((left + prev[i]) >> 1)) & 0xFF
        else:
            for i in range(row_bytes):
                left = cur[i - bpp] if i >= bpp else 0
                up = prev[i]
                up_left = prev[i - bpp] if i >= bpp else 0
                cur[i] = (src[i] + _paeth_predictor(left, up, up_left)) & 0xFF
        if color_type == 3:
            if bit_depth == 8:
                for x in range(width):
                    if cur[x] >= palette_count:
                        raise PipelineError(
                            "04_cook_assets",
                            "invalid_runtime2d_assets",
                            f"Indexed PNG '{name}' palette index {cur[x]} >= PLTE count {palette_count}",
                        )
            else:
                ppb = 8 // bit_depth
                mask = (1 << bit_depth) - 1
                for x in range(width):
                    bval = cur[x // ppb]
                    shift = (ppb - 1 - (x % ppb)) * bit_depth
                    idx = (bval >> shift) & mask
                    if idx >= palette_count:
                        raise PipelineError(
                            "04_cook_assets",
                            "invalid_runtime2d_assets",
                            f"Indexed PNG '{name}' palette index {idx} >= PLTE count {palette_count}",
                        )
        prev = cur
    return offset


def _validate_png_bytes(data: bytes, name: str) -> tuple[int, int]:
    """Perform full PNG chunk, CRC-32, IHDR, IEND, zlib inflate, and scanline unfilter validation (C12-01)."""
    if len(data) < 8 + 12 + 13 + 12 or len(data) > _PNG_MAX_FILE_BYTES or not data.startswith(_PNG_SIGNATURE):
        raise PipelineError(
            "04_cook_assets",
            "invalid_runtime2d_assets",
            f"PNG asset '{name}' has invalid signature or truncated length ({len(data)} bytes)",
        )
    seen_ihdr = False
    seen_iend = False
    width = 0
    height = 0
    bit_depth = 0
    color_type = 0
    interlace = 0
    palette_count = 0
    idat_parts: list[bytes] = []
    idat_size = 0
    pos = 8
    total_len = len(data)

    while pos < total_len:
        if total_len - pos < 12:
            raise PipelineError(
                "04_cook_assets",
                "invalid_runtime2d_assets",
                f"PNG asset '{name}' has truncated chunk header at offset {pos}",
            )
        chunk_len = struct.unpack(">I", data[pos : pos + 4])[0]
        chunk_type = data[pos + 4 : pos + 8]
        pos += 8
        if chunk_len > total_len - pos or (total_len - pos - chunk_len) < 4:
            raise PipelineError(
                "04_cook_assets",
                "invalid_runtime2d_assets",
                f"PNG asset '{name}' has truncated chunk payload for {chunk_type!r}",
            )
        chunk_data = data[pos : pos + chunk_len]
        stored_crc = struct.unpack(">I", data[pos + chunk_len : pos + chunk_len + 4])[0]
        computed_crc = zlib.crc32(data[pos - 4 : pos + chunk_len]) & 0xFFFFFFFF
        if stored_crc != computed_crc:
            raise PipelineError(
                "04_cook_assets",
                "invalid_runtime2d_assets",
                f"PNG asset '{name}' CRC-32 mismatch in chunk {chunk_type!r}",
            )
        pos += chunk_len + 4

        if not seen_ihdr:
            if chunk_type != b"IHDR" or chunk_len != 13:
                raise PipelineError(
                    "04_cook_assets",
                    "invalid_runtime2d_assets",
                    f"PNG asset '{name}' missing or malformed IHDR chunk",
                )
            width, height, bit_depth, color_type, compression, filter_method, interlace = struct.unpack(
                ">IIBBBBB", chunk_data
            )
            if width == 0 or height == 0 or width > _PNG_MAX_DIM or height > _PNG_MAX_DIM:
                raise PipelineError(
                    "04_cook_assets",
                    "invalid_runtime2d_assets",
                    f"PNG asset '{name}' dimensions out of range ({width}x{height})",
                )
            nrg1_bytes = width * height * 4 + _NRG1_HEADER_BYTES
            if nrg1_bytes > _PNG_MAX_NRG1_BYTES:
                raise PipelineError(
                    "04_cook_assets",
                    "invalid_runtime2d_assets",
                    f"PNG asset '{name}' RGBA8+NRG1 size ({nrg1_bytes} bytes for {width}x{height}) "
                    f"exceeds runtime limit ({_PNG_MAX_NRG1_BYTES} bytes)",
                )
            valid_depths = _PNG_VALID_DEPTHS.get(color_type)
            if compression != 0 or filter_method != 0 or interlace not in (0, 1) or not valid_depths or bit_depth not in valid_depths:
                raise PipelineError(
                    "04_cook_assets",
                    "invalid_runtime2d_assets",
                    f"PNG asset '{name}' uses unsupported IHDR format (colorType={color_type}, bitDepth={bit_depth})",
                )
            seen_ihdr = True
            continue

        if chunk_type == b"PLTE":
            if chunk_len == 0 or (chunk_len % 3) != 0 or chunk_len > 256 * 3:
                raise PipelineError(
                    "04_cook_assets",
                    "invalid_runtime2d_assets",
                    f"PNG asset '{name}' has malformed PLTE chunk",
                )
            palette_count = chunk_len // 3
        elif chunk_type == b"tRNS":
            if color_type == 3 and chunk_len > 256:
                raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"PNG asset '{name}' malformed indexed tRNS")
            if color_type == 0 and chunk_len != 2:
                raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"PNG asset '{name}' malformed grayscale tRNS")
            if color_type == 2 and chunk_len != 6:
                raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"PNG asset '{name}' malformed RGB tRNS")
        elif chunk_type == b"IDAT":
            idat_size += chunk_len
            if idat_size > _PNG_MAX_FILE_BYTES:
                raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"PNG asset '{name}' IDAT stream too large")
            idat_parts.append(chunk_data)
        elif chunk_type == b"IEND":
            if chunk_len != 0:
                raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"PNG asset '{name}' has non-empty IEND chunk")
            seen_iend = True
            break

    if not seen_ihdr or not seen_iend or idat_size == 0:
        raise PipelineError(
            "04_cook_assets",
            "invalid_runtime2d_assets",
            f"PNG asset '{name}' is incomplete (missing IHDR, IDAT, or IEND)",
        )
    if color_type == 3 and palette_count == 0:
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"Indexed PNG asset '{name}' missing PLTE chunk")

    if interlace == 0:
        expected_inflated = (_png_scanline_bytes(width, color_type, bit_depth) + 1) * height
    else:
        expected_inflated = 0
        for p in range(7):
            if width <= _ADAM7_X_START[p] or height <= _ADAM7_Y_START[p]:
                continue
            pw = (width - _ADAM7_X_START[p] + _ADAM7_X_STEP[p] - 1) // _ADAM7_X_STEP[p]
            ph = (height - _ADAM7_Y_START[p] + _ADAM7_Y_STEP[p] - 1) // _ADAM7_Y_STEP[p]
            expected_inflated += (_png_scanline_bytes(pw, color_type, bit_depth) + 1) * ph
    if expected_inflated > _PNG_MAX_INFLATED_BYTES:
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"PNG asset '{name}' inflated size exceeds limit")

    try:
        decomp = zlib.decompressobj()
        inflated = decomp.decompress(b"".join(idat_parts), _PNG_MAX_INFLATED_BYTES + 1)
        inflated += decomp.flush()
    except zlib.error as exc:
        raise PipelineError(
            "04_cook_assets",
            "invalid_runtime2d_assets",
            f"PNG asset '{name}' failed zlib decompression: {exc}",
        ) from exc
    if not decomp.eof or len(inflated) != expected_inflated:
        raise PipelineError(
            "04_cook_assets",
            "invalid_runtime2d_assets",
            f"PNG asset '{name}' decoded size mismatch (got {len(inflated)}, expected {expected_inflated})",
        )

    bpp_bits = _PNG_CHANNELS[color_type] * bit_depth
    bpp = bpp_bits // 8 if bpp_bits >= 8 else 1
    view = memoryview(inflated)
    if interlace == 0:
        row_bytes = _png_scanline_bytes(width, color_type, bit_depth)
        _unfilter_png_pass(view, 0, width, height, bpp, row_bytes, color_type, bit_depth, palette_count, name)
    else:
        off = 0
        for p in range(7):
            if width <= _ADAM7_X_START[p] or height <= _ADAM7_Y_START[p]:
                continue
            pw = (width - _ADAM7_X_START[p] + _ADAM7_X_STEP[p] - 1) // _ADAM7_X_STEP[p]
            ph = (height - _ADAM7_Y_START[p] + _ADAM7_Y_STEP[p] - 1) // _ADAM7_Y_STEP[p]
            row_bytes = _png_scanline_bytes(pw, color_type, bit_depth)
            off = _unfilter_png_pass(view, off, pw, ph, bpp, row_bytes, color_type, bit_depth, palette_count, name)
    return width, height


def _resolve_web_simulation_mode(project_cfg: dict[str, Any]) -> str:
    """Enforce C22-01 / docs/packaging.md §3 explicit simulationMode on Web (no default-sandbox fallback)."""
    r2d_raw = project_cfg.get("runtime2d", {})
    if not isinstance(r2d_raw, dict):
        raise PipelineError(
            "01_validate_config",
            "invalid_project_config",
            "'runtime2d' config must be a JSON object",
            {"field": "runtime2d"},
        )
    has_top = "simulationMode" in project_cfg
    has_r2d = "simulationMode" in r2d_raw
    top_val = project_cfg.get("simulationMode")
    r2d_val = r2d_raw.get("simulationMode")

    if not has_top and not has_r2d:
        raise PipelineError(
            "01_validate_config",
            "missing_simulation_mode",
            "Web runtime-2d requires explicit 'simulationMode': 'script-driven' "
            "(missing at 'simulationMode' and 'runtime2d.simulationMode'; implicit default-sandbox fallback was removed)",
            {
                "fields": ["simulationMode", "runtime2d.simulationMode"],
                "migration": "Set \"simulationMode\": \"script-driven\" and explicit \"entryScript\" in nova.project.json",
            },
        )
    if has_top and has_r2d and top_val != r2d_val:
        raise PipelineError(
            "01_validate_config",
            "conflicting_simulation_mode",
            f"Conflicting simulationMode values: root={top_val!r} vs runtime2d={r2d_val!r}",
            {
                "fields": ["simulationMode", "runtime2d.simulationMode"],
                "rootValue": top_val,
                "runtime2dValue": r2d_val,
                "migration": "Keep only one or ensure both specify \"script-driven\"",
            },
        )
    eff = top_val if has_top else r2d_val
    field_path = "simulationMode" if has_top else "runtime2d.simulationMode"
    if not isinstance(eff, str) or not eff.strip():
        raise PipelineError(
            "01_validate_config",
            "invalid_simulation_mode",
            f"Field '{field_path}' must be a non-empty string ('script-driven'), got {eff!r}",
            {"field": field_path, "migration": "Set \"simulationMode\": \"script-driven\""},
        )
    if eff == "default-sandbox":
        raise PipelineError(
            "01_validate_config",
            "legacy_sandbox_forbidden",
            f"Field '{field_path}'='default-sandbox' is rejected for formal Web runtime-2d delivery; "
            "migrate game rules into an explicit script-driven entryScript",
            {"field": field_path, "migration": "Migrate rules out of default-sandbox and set \"simulationMode\": \"script-driven\""},
        )
    if eff != "script-driven":
        raise PipelineError(
            "01_validate_config",
            "invalid_simulation_mode",
            f"Unsupported '{field_path}' value '{eff}' (expected 'script-driven')",
            {"field": field_path, "value": eff, "migration": "Set \"simulationMode\": \"script-driven\""},
        )
    return eff


def _validate_subpackage_closure(project_cfg: dict[str, Any]) -> None:
    """Validate subpackage names, dependency existence, and acyclicity (C12-01 + docs/packaging.md §4.2)."""
    raw_list = project_cfg.get("subpackages", [])
    if not isinstance(raw_list, list):
        raise PipelineError("04_cook_assets", "invalid_subpackages", "'subpackages' must be a JSON array")
    deps_by_name: dict[str, list[str]] = {"bootstrap": []}
    for sp in raw_list:
        if not isinstance(sp, dict):
            raise PipelineError("04_cook_assets", "invalid_subpackages", "Each subpackage entry must be an object")
        name = str(sp.get("name", ""))
        if not name or name == "bootstrap" or name in deps_by_name:
            raise PipelineError(
                "04_cook_assets",
                "duplicate_subpackage",
                f"Invalid or duplicate subpackage name '{name}'",
                {"subpackage": name},
            )
        deps = sp.get("dependencies", ["bootstrap"])
        if not isinstance(deps, list) or not all(isinstance(d, str) and d for d in deps):
            raise PipelineError(
                "04_cook_assets",
                "invalid_subpackages",
                f"Subpackage '{name}' has invalid dependencies list",
                {"subpackage": name},
            )
        deps_by_name[name] = list(deps)

    for name, deps in sorted(deps_by_name.items()):
        for dep in deps:
            if dep not in deps_by_name:
                raise PipelineError(
                    "04_cook_assets",
                    "missing_subpackage_dependency",
                    f"Subpackage '{name}' references undeclared dependency '{dep}'",
                    {"subpackage": name, "missingDependency": dep, "chain": [name, dep]},
                )

    visiting: list[str] = []
    visited: set[str] = set()

    def _dfs(node: str) -> None:
        if node in visited:
            return
        if node in visiting:
            cycle = visiting[visiting.index(node):] + [node]
            raise PipelineError(
                "04_cook_assets",
                "subpackage_dependency_cycle",
                f"Cyclic subpackage dependency: {' -> '.join(cycle)}",
                {"cycle": cycle},
            )
        visiting.append(node)
        for dep in deps_by_name[node]:
            _dfs(dep)
        visiting.pop()
        visited.add(node)

    for name in sorted(deps_by_name):
        _dfs(name)


def _validate_and_load_build_cache(cache_dir: Path) -> dict[str, Any]:
    """Validate an explicit build cache directory without ever borrowing ambient host caches."""
    index_path = cache_dir / "build_cache.json"
    if not index_path.exists():
        return {"schemaVersion": 1, "entries": {}}
    try:
        data = json.loads(index_path.read_text(encoding="utf-8"), object_pairs_hook=_reject_duplicate_json_keys)
    except (OSError, UnicodeDecodeError, json.JSONDecodeError, ValueError) as exc:
        raise PipelineError(
            "04_cook_assets",
            "corrupt_build_cache",
            f"Corrupt build cache index '{index_path}': {exc}",
            {"cacheDir": str(cache_dir)},
        ) from exc
    if not isinstance(data, dict) or data.get("schemaVersion") != 1 or not isinstance(data.get("entries"), dict):
        raise PipelineError(
            "04_cook_assets",
            "corrupt_build_cache",
            f"Invalid build cache schema in '{index_path}'",
            {"cacheDir": str(cache_dir)},
        )
    for key, rec in data["entries"].items():
        if not isinstance(rec, dict):
            raise PipelineError("04_cook_assets", "corrupt_build_cache", f"Malformed cache entry '{key}'")
        rel = rec.get("blobPath")
        expected_size = rec.get("sizeBytes")
        expected_sha = rec.get("sha256")
        if not isinstance(rel, str) or type(expected_size) is not int or not isinstance(expected_sha, str):
            raise PipelineError("04_cook_assets", "corrupt_build_cache", f"Incomplete cache entry '{key}'")
        try:
            blob = safe_join(cache_dir, rel, label="build cache blob")
        except PathTraversalError as exc:
            raise PipelineError("04_cook_assets", "corrupt_build_cache", str(exc)) from exc
        if not blob.is_file():
            raise PipelineError("04_cook_assets", "corrupt_build_cache", f"Missing cache blob '{rel}' for key '{key}'")
        raw = blob.read_bytes()
        if len(raw) != expected_size or sha256_hex(raw) != expected_sha:
            raise PipelineError(
                "04_cook_assets",
                "corrupt_build_cache",
                f"Corrupt cache blob '{rel}' for key '{key}' (size/SHA-256 mismatch)",
                {"key": key, "blobPath": rel},
            )
    return data


def _save_build_cache(cache_dir: Path, cache_data: dict[str, Any]) -> None:
    cache_dir.mkdir(parents=True, exist_ok=True)
    tmp_path = cache_dir / ".build_cache.json.tmp"
    final_path = cache_dir / "build_cache.json"
    tmp_path.write_text(json.dumps(cache_data, indent=2, sort_keys=True), encoding="utf-8", newline="\n")
    os.replace(tmp_path, final_path)


def _project_build_id(
    *, project_cfg: dict[str, Any], project_name: str, game_id: str, target: str, profile: str,
    policy: dict[str, Any], toolchain_identity: dict[str, Any], compile_native: bool,
    native_inputs: bool, template_digest: str, shader_source_fingerprints: dict[str, str],
    runtime_mode: str | None, web_script_profile: str, schema_hash: str, api_schema_sha256: str,
    feature_hash: str, source_fingerprints: dict[str, str], async_levels: bool,
    web_simulation_mode: str | None,
    runtime_cfg: dict[str, Any] | None = None,
    ui_cfg: dict[str, Any] | None = None,
) -> str:
    """Keep signed build identity and offline checks on the same canonical inputs."""
    build_id_seed = canonical_json_bytes({
        "projectName": project_name,
        **({"gameId": game_id} if runtime_mode == "runtime-2d" else {}),
        "target": target,
        "profile": profile,
        "backendType": policy["gpuBackend"],
        "abis": policy["abis"],
        **toolchain_identity,
        "compileNative": bool(compile_native),
        **({"nativeBuildInputs": True} if native_inputs else {}),
        "templateDigest": template_digest,
        **({"shaderPasses": project_cfg["shaderPasses"]} if project_cfg.get("shaderPasses") else {}),
        **({"shaderSources": shader_source_fingerprints} if shader_source_fingerprints else {}),
        **({"presentationCatalog": project_cfg["presentationCatalog"]} if project_cfg.get("presentationCatalog") is not None else {}),
        **({"presentationProfile": project_cfg["presentationProfile"]} if project_cfg.get("presentationProfile") is not None else {}),
        **({"featureSwitches": project_cfg["featureSwitches"]} if project_cfg.get("featureSwitches") is not None else {}),
        **({"runtimeMode": runtime_mode} if runtime_mode is not None else {}),
        **({"webScriptProfile": web_script_profile} if web_script_profile != "interpreter" else {}),
        "schemaHash": schema_hash,
        "apiSchemaSha256": api_schema_sha256,
        "featureHash": feature_hash,
        "sources": source_fingerprints,
        **({"entryScript": project_cfg["entryScript"]}
           if runtime_mode == "runtime-2d" and "entryScript" in project_cfg else {}),
        **({"levelSubpackages": project_cfg.get("subpackages", [])} if async_levels else {}),
        **({"runtime2d": project_cfg.get("runtime2d", {})} if runtime_mode == "runtime-2d" else {}),
        **({"simulationMode": web_simulation_mode} if runtime_mode == "runtime-2d" and web_simulation_mode is not None else {}),
        **({"vfxJson": project_cfg.get("vfxJson")} if runtime_mode == "runtime-2d" and project_cfg.get("vfxJson") is not None else {}),
        **({"runtime": runtime_cfg} if runtime_cfg else {}),
        **({"ui": ui_cfg} if ui_cfg else {}),
        "policyVersion": policy["policyVersion"],
    })
    return "nova-" + sha256_hex(build_id_seed)[:16]


def _compute_template_fingerprint(templates_root: Path, target: str) -> str:
    """Hash all files in templates/<target>/ so template edits produce a distinct buildId (docs/packaging.md §3)."""
    tdir = templates_root / target
    if not tdir.is_dir():
        return ""
    h_items: list[dict[str, str]] = []
    files = list(tdir.rglob("*"))
    if target in NATIVE_TARGETS:
        files.extend((templates_root / "native").rglob("*"))
        files.extend((templates_root / "web").glob("runtime2d_nano_aot_*"))
    for fpath in sorted(p for p in files if p.is_file()):
        h_items.append({
            "path": fpath.relative_to(templates_root).as_posix(),
            "sha256": sha256_hex(fpath.read_bytes()),
        })
    return sha256_hex(canonical_json_bytes(h_items))


def _check_publish_disk_space(parent_dir: Path, required_bytes: int) -> None:
    """Verify sufficient free disk space before committing a staged package (docs/packaging.md §3)."""
    if required_bytes <= 0:
        return
    usage = shutil.disk_usage(parent_dir)
    if usage.free < required_bytes:
        raise PipelineError(
            "09_smoke_report",
            "insufficient_disk_space",
            f"Insufficient free disk space to publish package: free={usage.free} < required={required_bytes}",
            {"freeBytes": usage.free, "requiredBytes": required_bytes},
        )


_NODE_BROTLI_BATCH_JS = r"""
const zlib = require('node:zlib');
const fs = require('node:fs');
const buf = fs.readFileSync(0);
let off = 0;
const count = buf.readUInt32LE(off); off += 4;
const sizes = [];
const opts = {
  params: {
    [zlib.constants.BROTLI_PARAM_QUALITY]: 11,
    [zlib.constants.BROTLI_PARAM_LGWIN]: 22,
  },
};
for (let i = 0; i < count; ++i) {
  const len = buf.readUInt32LE(off); off += 4;
  const slice = buf.subarray(off, off + len); off += len;
  const compressed = zlib.brotliCompressSync(slice, opts);
  const restored = zlib.brotliDecompressSync(compressed);
  if (!restored.equals(slice)) {
    process.stderr.write('brotli_roundtrip_failed\n');
    process.exit(2);
  }
  sizes.push(compressed.length);
}
process.stdout.write(JSON.stringify({
  sizes,
  version: 'node-zlib-' + (process.versions.brotli || 'unknown'),
}));
"""


def _brotli_q11_sizes_batch(
    blobs: list[bytes], env: dict[str, str] | None = None,
) -> tuple[list[int], str]:
    """Measure deterministic Brotli (quality=11, lgwin=22) byte lengths with round-trip verification."""
    if _brotli_mod is not None:
        sizes: list[int] = []
        for data in blobs:
            compressed = _brotli_mod.compress(data, quality=11, lgwin=22)
            if _brotli_mod.decompress(compressed) != data:
                raise PipelineError("07_assemble_sign", "brotli_roundtrip_failed", "Brotli q=11 lgwin=22 round-trip mismatch")
            sizes.append(len(compressed))
        return sizes, str(getattr(_brotli_mod, "__version__", "unknown"))

    node = shutil.which("node", path=env.get("PATH") if env is not None else None)
    if not node:
        raise PipelineError(
            "07_assemble_sign",
            "missing_brotli_compressor",
            "Brotli measurement requires either the Python 'brotli' package or Node.js built-in node:zlib",
        )
    parts = [struct.pack("<I", len(blobs))]
    for data in blobs:
        parts.append(struct.pack("<I", len(data)))
        parts.append(data)
    proc = subprocess.run(
        [node, "-e", _NODE_BROTLI_BATCH_JS],
        env=env,
        input=b"".join(parts),
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        shell=False,
        timeout=120,
        check=False,
    )
    if proc.returncode != 0:
        err_text = proc.stderr.decode("utf-8", errors="replace").strip()
        code = "brotli_roundtrip_failed" if "brotli_roundtrip_failed" in err_text else "missing_brotli_compressor"
        raise PipelineError("07_assemble_sign", code, f"Node Brotli q=11 lgwin=22 failed: {err_text}")
    payload = json.loads(proc.stdout.decode("utf-8"))
    sizes_out = payload.get("sizes")
    if not isinstance(sizes_out, list) or len(sizes_out) != len(blobs):
        raise PipelineError("07_assemble_sign", "brotli_roundtrip_failed", "Malformed Node Brotli batch reply")
    return [int(s) for s in sizes_out], str(payload.get("version", "node-zlib-unknown"))


def _brotli_q11_size(data: bytes) -> int:
    """Measure deterministic Brotli (quality=11, lgwin=22) compressed byte length with round-trip verification."""
    sizes, _ = _brotli_q11_sizes_batch([data])
    return sizes[0]


def _compute_web_brotli_budget(
    package_stage: Path,
    artifact_list: list[dict[str, Any]],
    wasm_name: str,
    env: dict[str, str] | None = None,
) -> dict[str, Any]:
    """Compute honest Brotli (q=11, lgwin=22) sizes for WASM, JS glue/host, and all first-load assets."""
    wasm_raw = 0
    wasm_br = 0
    js_raw = 0
    js_br = 0
    assets_raw = 0
    assets_br = 0
    server_raw = 0
    server_br = 0
    subpkg_raw = 0
    subpkg_br = 0
    files: list[dict[str, Any]] = []

    ordered_arts = sorted(artifact_list, key=lambda a: a["path"])
    raw_blobs = [(package_stage / str(art["path"])).read_bytes() for art in ordered_arts]
    br_sizes, brotli_version = _brotli_q11_sizes_batch(raw_blobs, env)

    for art, raw, br_len in zip(ordered_arts, raw_blobs, br_sizes):
        rel = str(art["path"])
        raw_len = len(raw)
        low = rel.lower()
        if rel == wasm_name or low.endswith(".wasm"):
            cat = "wasm"
            wasm_raw += raw_len
            wasm_br += br_len
        elif low.endswith(".js") or low.endswith(".mjs"):
            cat = "js_glue"
            js_raw += raw_len
            js_br += br_len
        elif low.startswith("subpackages/"):
            cat = "subpackage"
            subpkg_raw += raw_len
            subpkg_br += br_len
        elif low == "headers.json":
            cat = "server_config"
            server_raw += raw_len
            server_br += br_len
        else:
            cat = "asset"
            assets_raw += raw_len
            assets_br += br_len
        files.append({
            "path": rel,
            "category": cat,
            "rawBytes": raw_len,
            "brotliBytes": br_len,
        })

    return {
        "brotliParams": {
            "quality": 11,
            "lgwin": 22,
            "brotliVersion": brotli_version,
        },
        "wasmRawBytes": wasm_raw,
        "wasmBrotliBytes": wasm_br,
        "jsGlueRawBytes": js_raw,
        "jsGlueBrotliBytes": js_br,
        "assetsRawBytes": assets_raw,
        "assetsBrotliBytes": assets_br,
        "firstLoadTotalRawBytes": wasm_raw + js_raw + assets_raw,
        "firstLoadTotalBrotliBytes": wasm_br + js_br + assets_br,
        "serverConfigRawBytes": server_raw,
        "serverConfigBrotliBytes": server_br,
        "subpackagesRawBytes": subpkg_raw,
        "subpackagesBrotliBytes": subpkg_br,
        "excludesManifestSelf": True,
        "files": files,
    }


def _locale_csv_sizes(payload: bytes, path: str) -> dict[bytes, int]:
    """Check the same basic table limits for source scripts and frozen programs."""
    text_sizes = {}
    try:
        if not payload or len(payload) > 16 * 1024 * 1024 or b"\0" in payload:
            raise ValueError("CSV must be nonempty, NUL-free and at most 16 MiB")
        # StringTable accepts blank lines, headerless records and a key,text header.
        rows = csv.reader(io.StringIO(payload.decode("utf-8-sig"), newline=None), strict=True)
        first = True
        for row in rows:
            if not row:
                continue
            if not 2 <= len(row) <= 4:
                raise ValueError(f"invalid text record on line {rows.line_num}")
            header = first and row[:2] == ["key", "text"]
            first = False
            if header:
                continue
            key = row[0].encode("utf-8")
            if not re.fullmatch(rb"[A-Za-z0-9._:\-\x80-\xff]{1,96}", key):
                raise ValueError(f"invalid key on line {rows.line_num}")
            if key in text_sizes:
                raise ValueError(f"duplicate key on line {rows.line_num}")
            size = len(row[1].encode("utf-8"))
            if size > 1024:
                raise ValueError(f"text exceeds 1024 bytes on line {rows.line_num}")
            if len(row) == 4 and len(row[3].encode("utf-8")) > 256:
                raise ValueError(f"note exceeds 256 bytes on line {rows.line_num}")
            text_sizes[key] = size
            if len(text_sizes) > 4096:
                raise ValueError("CSV exceeds 4096 entries")
        if first:
            raise ValueError("CSV contains no records or header")
    except (csv.Error, ValueError) as exc:
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"Locale '{path}': {exc}") from exc
    return text_sizes


def _frozen_locale_template_vars(package: Path, assets: dict[str, dict[str, Any]]) -> dict[str, str]:
    """Generate the Nano AOT key union from the same cooked CSVs consumed by the Web host."""
    text_sizes: dict[bytes, int] = {}
    for asset_key, _ in locale_assets(assets):
        entry = assets[asset_key]
        path = entry["path"]
        payload = safe_join(package, path, label="locale CSV").read_bytes()
        if sha256_hex(payload) != entry["sha256"]:
            raise PipelineError("04_cook_assets", "source_changed", f"Locale changed during export: {path}")
        for key, size in _locale_csv_sizes(payload, path).items():
            # Missing translations may fall back to the key itself.
            text_sizes[key] = max(text_sizes.get(key, len(key)), size)
            if len(text_sizes) > 256:
                raise PipelineError("04_cook_assets", "invalid_runtime2d_assets",
                                    "Nano AOT locale table exceeds 256 unique keys")
    # Each key and its longest translation are separate NUL-terminated UTF-8 strings.
    size_bytes = sum(len(key) + size + 2 for key, size in text_sizes.items())
    return {
        "FROZEN_LOCALE_KEYS_INIT": "".join(
            '"' + "".join(f"\\x{b:02X}" for b in key) + '",' for key in sorted(text_sizes)
        ),
        "FROZEN_LOCALE_BUFFER_BYTES": str(max(1, size_bytes)),
    }


def _web_project_path(path: Any, suffix: str = "") -> bool:
    """Only accept literal project paths whose URL and VFS identities agree."""
    return (
        isinstance(path, str) and path.lower().endswith(suffix)
        and not re.search(r"[\\:%?#\x00-\x1f\x7f]", path)
        and all(part not in ("", ".", "..") for part in path.split("/"))
    )


def _reject_json_constant(token: str) -> None:
    raise ValueError(f"Invalid JSON constant {token}")


def _validate_atlas_manifest(name: str, atlas: Any, png_sizes: dict[str, tuple[int, int]]) -> None:
    """Check the same atlas references and integer bounds as the Web host before signing."""
    def invalid(reason: str) -> PipelineError:
        return PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"Atlas '{name}': {reason}")

    if not _web_project_path(name, ".json"):
        raise invalid("invalid project path")
    version = atlas.get("schemaVersion") if isinstance(atlas, dict) else None
    if type(version) is not int or version != 1:
        raise invalid("expected schemaVersion 1")
    textures = atlas.get("textures")
    if not isinstance(textures, list) or not 1 <= len(textures) <= 64:
        raise invalid("textures must contain 1..64 entries")
    seen_ids: set[int] = set()
    for index, texture in enumerate(textures):
        if not isinstance(texture, dict):
            raise invalid(f"textures[{index}] must be an object")
        asset_id = texture.get("textureAssetId")
        if type(asset_id) is not int or not 1 <= asset_id <= (1 << 53) - 1 or asset_id in seen_ids:
            raise invalid(f"textures[{index}].textureAssetId must be a unique positive safe integer")
        seen_ids.add(asset_id)
        path = texture.get("path")
        if not _web_project_path(path, ".png") or path not in png_sizes:
            raise invalid(f"textures[{index}].path must reference a PNG listed in requiredProjectFiles")
        size = texture.get("width"), texture.get("height")
        if any(type(n) is not int or not 1 <= n <= _PNG_MAX_DIM for n in size) or size != png_sizes[path]:
            raise invalid(f"textures[{index}] expects dimensions in 1..{_PNG_MAX_DIM} matching '{path}' {png_sizes[path]}")
        nrg1_bytes = size[0] * size[1] * 4 + _NRG1_HEADER_BYTES
        if nrg1_bytes > _PNG_MAX_NRG1_BYTES:
            raise invalid(
                f"textures[{index}] RGBA8+NRG1 size ({nrg1_bytes} bytes for {size[0]}x{size[1]}) "
                f"exceeds runtime limit ({_PNG_MAX_NRG1_BYTES} bytes)"
            )
        if not isinstance(texture.get("premultiplied", False), bool):
            raise invalid(f"textures[{index}].premultiplied must be boolean")
        try:
            parse_atlas_tiles(texture)
        except ValueError as exc:
            raise invalid(f"textures[{index}].{exc}") from exc


def _validate_emitter_textures(name: str, emitter: dict[str, Any], atlas: dict[str, Any] | None) -> None:
    """Only accept builtins or an unambiguous original path in the validated project atlas."""
    builtins = {"particle", "white", "trail", "sprite", "tex/particle", "tex/white", "tex/trail", "tex/sprite"}
    paths = [t["path"] for t in atlas["textures"]] if atlas is not None else []
    outputs = emitter.get("outputs")
    entries = [("textureKey", emitter.get("textureKey", ""))]
    if isinstance(outputs, list):
        entries.extend((f"outputs[{i}].textureKey", o["textureKey"])
                       for i, o in enumerate(outputs) if isinstance(o, dict) and "textureKey" in o)
    for field, key in entries:
        if not isinstance(key, str) or "\0" in key or len(key.encode("utf-8", "surrogatepass")) > 63:
            reason = "must be a string of at most 63 UTF-8 bytes without NUL"
        elif not key or key in builtins:
            continue
        elif paths.count(key) == 1:
            continue
        else:
            reason = ("matches multiple atlas IDs" if key in paths else "is not a builtin or registered atlas PNG")
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"vfxJson '{name}': {field} {reason}")


def _validate_vfx_emitter(name: str, data: bytes, tool: Path | None, env: dict[str, str]) -> None:
    """Run the High-tier runtime loader on the same frozen bytes delivered to the host."""
    try:
        cli = resolve_effect_compiler(tool, env)
    except BakerBridgeError as exc:
        raise PipelineError("04_cook_assets", exc.code, exc.message, exc.details) from exc
    if cli is None:
        raise PipelineError("04_cook_assets", "missing_effect_compiler_tool",
                            f"vfxJson '{name}' requires nova_vfx_cook_cli via --effect-compiler or NOVA_VFX_COOK_CLI")
    try:
        # A fixed ASCII basename also works with the Windows host CLI's narrow fopen.
        with tempfile.TemporaryDirectory(prefix="nova-emitter-") as tmp:
            work = Path(tmp)
            (work / "emitter.json").write_bytes(data)
            rc, output = _run_tool_argv([str(cli), "validate-emitter", "emitter.json"], cwd=work, env=env, timeout=30)
    except (OSError, subprocess.TimeoutExpired) as exc:
        raise PipelineError("04_cook_assets", "vfx_emitter_tool_failed",
                            f"vfxJson '{name}' validation tool failed: {exc}") from exc
    if rc == 1:
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"vfxJson '{name}': {output.strip()[:512]}")
    try:
        receipt = json.loads(output) if rc == 0 else None
    except ValueError:
        receipt = None
    if (not isinstance(receipt, dict) or receipt.get("ok") is not True
            or receipt.get("kind") != "vfx-emitter" or receipt.get("sourceSha256") != sha256_hex(data)):
        raise PipelineError("04_cook_assets", "vfx_emitter_tool_failed",
                            f"vfxJson '{name}' requires matching nova_vfx_cook_cli validate-emitter (rc={rc})")


def _script_level_table(
    project_dir: Path, project_cfg: dict[str, Any], runtime: dict[str, Any],
    package: Path, assets: dict[str, dict[str, Any]],
) -> list[dict[str, Any]]:
    """Bind the application level manifest to already cooked web definitions."""
    def require(condition: bool, message: str) -> None:
        if not condition:
            raise ValueError(f"asyncLevelLoading: {message}")

    def parse(raw: bytes) -> dict[str, Any]:
        obj = json.loads(raw.decode("utf-8-sig"), parse_constant=_reject_json_constant,
                         object_pairs_hook=_reject_duplicate_json_keys)
        require(isinstance(obj, dict), "expected a JSON object")
        return obj

    def definition(rel: str) -> dict[str, Any]:
        require(_web_project_path(rel) and rel.endswith(".json"), f"invalid JSON path {rel!r}")
        item = assets.get(f"json:{rel}")
        require(item and item["path"] == f"content/{rel}", f"{rel} missing from requiredProjectFiles")
        require(0 < item["sizeBytes"] <= 4 * 1024 * 1024, f"invalid size for {rel}")
        data = safe_join(package, item["path"], label="level definition").read_bytes()
        require(len(data) == item["sizeBytes"] and sha256_hex(data) == item["sha256"], f"changed {rel}")
        result = parse(data)
        require(type(result.get("schemaVersion")) is int and result["schemaVersion"] == 1, f"bad schema for {rel}")
        return result

    require(runtime.get("simulationMode") == "script-driven", "script-driven mode required")
    source = project_cfg["runtime2d"]
    manifest = definition(source.get("levelManifestJson"))
    levels = manifest.get("levels")
    require(isinstance(levels, list) and 1 <= len(levels) <= 256, "expected 1..256 levels")
    owners = {}
    for part in project_cfg.get("subpackages", []):
        name = validate_identifier(part["name"], label="level subpackage")
        require(re.fullmatch(r"[A-Za-z0-9_-]+", name), f"invalid web subpackage {name}")
        files = part.get("assets", [])
        require(isinstance(files, list), f"invalid assets in {name}")
        for path in files:
            require(_web_project_path(path), f"invalid asset path in {name}")
            owners.setdefault(path.casefold(), []).append((name, path))
    seen_ids, seen_paths = set(), set()
    result = []
    for row in levels:
        require(isinstance(row, dict) and row.get("expectFailure") is None, "expected positive level declarations")
        level, scene = row.get("levelId"), row.get("sceneName")
        require(type(level) is int and 0 < level <= 0xffffffff and level not in seen_ids, "invalid or duplicate levelId")
        require(isinstance(scene, str) and scene.strip() and "\x00" not in scene and len(scene.encode()) < 48,
                f"invalid sceneName for level {level}")
        rel = row.get("definitionPath")
        spec = definition(rel)
        require(rel.casefold() not in seen_paths and len(f"res://content/{rel}".encode()) < 256,
                f"duplicate or long path for level {level}")
        require(type(spec.get("levelId")) is int and (spec["levelId"], spec.get("sceneName")) == (level, scene),
                f"definition identity mismatch for level {level}")
        owner = row.get("subpackage")
        require(isinstance(owner, str) and owners.get(rel.casefold(), []) == ([] if owner == "bootstrap" else [(owner, rel)]),
                f"subpackage mismatch for {rel}")
        if level == runtime["initialLevelId"]:
            require(owner == "bootstrap" and source.get("initialSceneName", "stage_01") == scene,
                    "initial level must match bootstrap and initialSceneName")
        else:
            require(owner != "bootstrap", f"noninitial level {level} requires a subpackage")
        # The optional authoring envelope is covered by the digest in the source manifest.
        # Its bytes are distinct from both the shipped index and the definition JSON.
        if any(k in row for k in ("bundlePath", "bundleSizeBytes", "expectedSha256")):
            package_path = row.get("bundlePath")
            require(_web_project_path(package_path, ".pak") and type(row.get("bundleSizeBytes")) is int,
                    f"invalid source bundle declaration for level {level}")
            expected = [] if owner == "bootstrap" else [(owner, package_path)]
            require(owners.get(package_path.casefold(), []) == expected, f"source bundle owner for level {level}")
            origin = safe_join(project_dir, package_path, label="level source bundle")
            require(origin.is_file(), f"missing source bundle for level {level}")
            require(origin.stat().st_size == row["bundleSizeBytes"], f"source bundle size for level {level}")
            raw = origin.read_bytes()
            require(len(raw) == row["bundleSizeBytes"] and sha256_hex(raw) == row.get("expectedSha256"),
                    f"source bundle digest for level {level}")
            wrapper = parse(raw)
            require(wrapper.get("bundleFormat") == "nova-g16-level-v1" and type(wrapper.get("levelId")) is int
                    and (wrapper["levelId"], wrapper.get("sceneName"), wrapper.get("subpackage")) == (level, scene, owner)
                    and canonical_json_bytes(wrapper.get("definition")) == canonical_json_bytes(spec),
                    f"source bundle identity or definition mismatch for level {level}")
        seen_ids.add(level)
        seen_paths.add(rel.casefold())
        result.append(dict(levelId=level, sceneName=scene, path=f"content/{rel}", subpackage=owner))
    require(runtime["initialLevelId"] in seen_ids, "missing initial level")
    return result


def _script_level_code(
    package: Path, runtime: dict[str, Any], assets: dict[str, dict[str, Any]], templates_root: Path, *, enabled: bool,
) -> str:
    """Keep disabled exports empty and reject stale host/engine templates on explicit opt-in."""
    rows = runtime.get("scriptLevelAssets")
    if not enabled:
        if "scriptLevelAssets" in runtime or "scriptLevelAssetsSha256" in runtime:
            raise ValueError("unexpected script level table")
        return ""
    if not isinstance(rows, list) or not rows:
        raise ValueError("missing or empty script level table")
    for name, marker in (("runtime2d_main.cpp.tmpl", "{{APPLY_SCRIPT_LEVEL_ASSETS}}"),
                         ("runtime2d_host.js.tmpl", "{{SCRIPT_LEVEL_ASSETS_SHA256}}")):
        template = safe_join(templates_root, f"web/{name}", label="web level template")
        if template.read_text(encoding="utf-8").count(marker) != 1:
            raise ValueError(f"{name} requires exactly one {marker}")
    if sha256_hex(canonical_json_bytes(rows)) != runtime.get("scriptLevelAssetsSha256"):
        raise ValueError("script level table mismatch")

    def literal(value: str) -> str:
        data = value.encode('utf-8')
        text = ''.join(f'\\x{byte:02x}' for byte in data)
        return f'{{"{text}", {len(data)}u}}'

    cpp = ["static constexpr nova::runtime2d::RuntimeLevelAsset projectLevels[] = {"]
    for row in rows:
        path = row["path"]
        item = assets["json:" + path.removeprefix("content/")]
        raw = safe_join(package, path, label="level asset").read_bytes()
        if item["path"] != path or len(raw) != item["sizeBytes"] or sha256_hex(raw) != item["sha256"]:
            raise ValueError(f"level changed while generating: {path}")
        digest = ", ".join(f"0x{x:02x}" for x in bytes.fromhex(item["sha256"]))
        cpp.append(f"    {{{row['levelId']}u, {literal(row['sceneName'])}, {literal('res://' + path)}, "
                   f"{len(raw)}u, {{{digest}}}}},")
    cpp.extend(["};", f"cfg.scriptLevelAssets = {{projectLevels, {len(rows)}u}};"])
    return "\n    ".join(cpp)


def _validated_project_files(project_dir: Path, project_cfg: dict[str, Any]) -> dict[str, Path]:
    raw_req_deps = project_cfg.get("requiredProjectFiles", [])
    if not isinstance(raw_req_deps, list):
        raise PipelineError("01_validate_config", "invalid_project_config", "'requiredProjectFiles' must be an array")
    required_deps: list[str] = []
    seen_req_deps: set[str] = set()
    for dep in raw_req_deps:
        if not isinstance(dep, str) or not dep.strip():
            raise PipelineError("01_validate_config", "invalid_project_config", "requiredProjectFiles entries must be non-empty strings")
        if dep in seen_req_deps:
            raise PipelineError("01_validate_config", "invalid_project_config", f"Duplicate requiredProjectFiles entry '{dep}'")
        seen_req_deps.add(dep)
        required_deps.append(dep)
    missing_deps: list[str] = []
    validated_dep_paths: dict[str, Path] = {}
    for dep in required_deps:
        try:
            dep_path = safe_join(project_dir, dep, label="requiredProjectFiles entry")
        except PathTraversalError as exc:
            raise PipelineError("01_validate_config", "path_traversal_rejected", str(exc), {"path": dep}) from exc
        validated_dep_paths[dep] = dep_path
        if not dep_path.is_file():
            missing_deps.append(dep)
    if missing_deps:
        raise PipelineError(
            "01_validate_config",
            "missing_project_dependency",
            f"Missing required project dependencies: {', '.join(missing_deps)}",
            {"missingDependencies": missing_deps},
        )
    return validated_dep_paths


def _resolve_runtime2d_entry(
    project_cfg: dict[str, Any], deps: dict[str, Path], *, stage: str = "04_cook_assets"
) -> str:
    """Select the same explicit entry for development checks and both delivery profiles."""
    r2d_raw = project_cfg.get("runtime2d", {})
    has_top_entry = "entryScript" in project_cfg and project_cfg.get("entryScript") is not None
    has_r2d_entry = "entryScript" in r2d_raw and r2d_raw.get("entryScript") is not None
    if has_top_entry and has_r2d_entry and project_cfg.get("entryScript") != r2d_raw.get("entryScript"):
        raise PipelineError(
            stage,
            "conflicting_entry_script",
            f"Conflicting entryScript values: root={project_cfg.get('entryScript')!r} vs runtime2d={r2d_raw.get('entryScript')!r}",
            {"fields": ["entryScript", "runtime2d.entryScript"]},
        )
    script_rel = project_cfg.get("entryScript") if has_top_entry else r2d_raw.get("entryScript")
    if not isinstance(script_rel, str) or not script_rel.strip() or script_rel not in deps:
        raise PipelineError(
            stage,
            "missing_or_empty_script",
            "runtime-2d script-driven delivery requires an explicit non-empty 'entryScript' listed in requiredProjectFiles "
            "(automatic fallback to lexicographically first .das file is disabled)",
            {"field": "entryScript"},
        )
    return script_rel


def _cook_runtime2d_assets(
    project_cfg: dict[str, Any],
    deps: dict[str, Path],
    hashes: dict[str, str],
    content_dir: Path,
    *,
    dynamic_script_allowed: bool,
    web_script_profile: str = "interpreter",
    effect_compiler_path: Path | None = None,
    env: dict[str, str] | None = None,
) -> tuple[dict[str, Any], dict[str, dict[str, Any]], str, bytes | None]:
    """Cook generic runtime-2d project content with strict PKG-05 non-empty validation (zero sample fallback)."""
    if not deps:
        raise PipelineError(
            "04_cook_assets",
            "missing_required_content",
            "runtime-2d delivery requires non-empty requiredProjectFiles (UI layout and script/content); "
            "refusing to fall back to built-in sample content",
        )

    def read_dep_bytes(name: str) -> bytes:
        data = deps[name].read_bytes()
        if sha256_hex(data) != hashes[name]:
            raise PipelineError("04_cook_assets", "source_changed", f"Changed during export: {name}")
        return data

    def decode_non_empty_utf8(name: str, data: bytes, *, err_code: str, label: str) -> str:
        try:
            text = data.decode("utf-8-sig")
        except UnicodeDecodeError as exc:
            raise PipelineError("04_cook_assets", err_code, f"{label} '{name}' is not valid UTF-8: {exc}") from exc
        if not text.strip():
            raise PipelineError("04_cook_assets", err_code, f"{label} '{name}' must not be empty")
        return text

    r2d_raw = project_cfg.get("runtime2d", {})
    if not isinstance(r2d_raw, dict):
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", "'runtime2d' config must be a JSON object")
    atlas_rel = r2d_raw.get("atlasManifestJson")
    if "atlasManifestJson" in r2d_raw and (
        not _web_project_path(atlas_rel, ".json") or atlas_rel not in deps
    ):
        raise PipelineError(
            "04_cook_assets", "invalid_runtime2d_assets",
            "runtime2d.atlasManifestJson must reference a JSON file listed in requiredProjectFiles",
        )
    atlas = None
    map_rel = r2d_raw.get("actionMapJson")
    if "actionMapSha256" in r2d_raw or "actionMapJson" in project_cfg:
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets",
                            "Use runtime2d.actionMapJson. Its digest is generated by the builder")
    if "actionMapJson" in r2d_raw and (not _web_project_path(map_rel, ".json") or map_rel not in deps):
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets",
                            "runtime2d.actionMapJson must reference a JSON file in requiredProjectFiles")
    graph_rel = r2d_raw.get("localeFallbackGraphJson")
    if "localeFallbackGraphJson" in r2d_raw and (
        not _web_project_path(graph_rel, ".json") or graph_rel not in deps
    ):
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets",
                            "runtime2d.localeFallbackGraphJson must reference a JSON file in requiredProjectFiles")
    locale_graph = None
    exported_input_config: dict[str, Any] | None = None

    # Validate any declared JSON data/level files in requiredProjectFiles (reject empty/corrupt JSON).
    for dep_name in sorted(deps):
        if dep_name.lower().endswith(".json"):
            raw_json = decode_non_empty_utf8(
                dep_name, read_dep_bytes(dep_name), err_code="invalid_runtime2d_assets", label="JSON asset"
            )
            try:
                parsed = json.loads(
                    raw_json, parse_constant=_reject_json_constant,
                    object_pairs_hook=_reject_duplicate_json_keys if dep_name in (atlas_rel, graph_rel, map_rel) else None,
                )
                if dep_name == atlas_rel:
                    atlas = parsed
                if dep_name == graph_rel:
                    locale_graph = parsed
                if dep_name == map_rel:
                    exported_input_config = export_project_input_config(parsed)
            except (ValueError, RecursionError) as exc:
                raise PipelineError(
                    "04_cook_assets", "invalid_runtime2d_assets", f"Malformed JSON asset '{dep_name}': {exc}"
                ) from exc
            if not isinstance(parsed, (dict, list)) or len(parsed) == 0:
                raise PipelineError(
                    "04_cook_assets",
                    "missing_or_empty_layout",
                    f"JSON layout/data asset '{dep_name}' must be a non-empty JSON object or array",
                )

    # Validate UI layout (.rml & .rcss) strictly: NEVER fall back to sample HUD files!
    rml_rel = project_cfg.get("uiRml") or next((n for n in sorted(deps) if n.lower().endswith(".rml")), None)
    if not rml_rel or rml_rel not in deps:
        raise PipelineError(
            "04_cook_assets",
            "missing_or_empty_layout",
            "runtime-2d delivery requires a non-empty .rml UI layout listed in requiredProjectFiles (uiRml)",
        )
    rml_bytes = read_dep_bytes(rml_rel)
    rml_text = decode_non_empty_utf8(rml_rel, rml_bytes, err_code="missing_or_empty_layout", label="UI RML layout")
    low_rml = rml_text.lower()
    if "<rml" not in low_rml or "<body" not in low_rml:
        raise PipelineError(
            "04_cook_assets",
            "missing_or_empty_layout",
            f"UI RML layout '{rml_rel}' must contain valid <rml> and <body> elements",
        )

    rcss_rel = project_cfg.get("uiRcss") or next((n for n in sorted(deps) if n.lower().endswith(".rcss")), None)
    if not rcss_rel or rcss_rel not in deps:
        raise PipelineError(
            "04_cook_assets",
            "missing_or_empty_layout",
            "runtime-2d delivery requires a non-empty .rcss stylesheet listed in requiredProjectFiles (uiRcss)",
        )
    rcss_bytes = read_dep_bytes(rcss_rel)
    decode_non_empty_utf8(rcss_rel, rcss_bytes, err_code="missing_or_empty_layout", label="UI RCSS stylesheet")

    # Simulation mode & runtime2d viewport/scene metadata (C22-01: explicit script-driven only, zero default-sandbox fallback).
    sim_mode = _resolve_web_simulation_mode(project_cfg)

    # Validate explicit entryScript strictly (zero lexicographic .das fallback, must live in requiredProjectFiles & export on_step).
    script_rel = _resolve_runtime2d_entry(project_cfg, deps)
    script_bytes = read_dep_bytes(script_rel)
    script_text = decode_non_empty_utf8(
        script_rel, script_bytes, err_code="missing_or_empty_script", label="daScript entry"
    )
    if not re.search(r"(?m)\bdef\s+[A-Za-z_]\w*\s*\(", script_text):
        raise PipelineError(
            "04_cook_assets",
            "missing_or_empty_script",
            f"daScript entry '{script_rel}' must define at least one 'def <fn>(...)' function",
        )
    if not re.search(r"(?m)\bdef\s+on_step\s*\(", script_text):
        raise PipelineError(
            "04_cook_assets",
            "missing_or_empty_script",
            f"script-driven entryScript '{script_rel}' must export 'def on_step(...)'",
        )
    if web_script_profile == "nano-aot":
        if dynamic_script_allowed:
            raise PipelineError(
                "04_cook_assets",
                "incompatible_web_script_profile",
                "webScriptProfile 'nano-aot' requires a static profile (release-2d-web-static), not a source-hosted profile",
                {"webScriptProfile": web_script_profile},
            )
        script_backend = "dascript_nano_aot"
    else:
        script_backend = "dascript" if dynamic_script_allowed else "none"
    if script_backend == "none":
        raise PipelineError(
            "04_cook_assets",
            "script_driven_requires_script_backend",
            "simulationMode 'script-driven' requires an active script backend (source-hosted interpreter or static web nano-aot); "
            "refusing to fall back to default sandbox",
        )

    # Optional localization CSV overrides (zh-Hans / en-US / zh-Hant + any additional BCP-47 locales).
    loc_cfg = project_cfg.get("locales", {})
    if not isinstance(loc_cfg, dict):
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", "'locales' must be a JSON object")
    locale_files = dict(loc_cfg)
    fixed_keys = {tag: key for key, tag in FIXED_LOCALES.items()}
    # Keep the legacy fixed-name lookup, but do not silently select among ambiguous files.
    for tag in fixed_keys:
        if tag not in locale_files:
            matches = [path for path in deps if path.rsplit("/", 1)[-1].lower() == tag.lower() + ".csv"]
            if len(matches) > 1:
                raise PipelineError("04_cook_assets", "invalid_runtime2d_assets",
                                    f"Duplicate locale {tag!r}: declare one file in locales")
            if matches:
                locale_files[tag] = matches[0]
    try:
        locale_meta = resolve_locale_graph(r2d_raw, locale_files, locale_graph)
    except ValueError as exc:
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", str(exc)) from exc
    locale_payloads: list[tuple[str, str, bytes]] = []
    for tag, loc_rel in sorted(locale_files.items()):
        if not isinstance(loc_rel, str) or loc_rel not in deps:
            raise PipelineError("04_cook_assets", "invalid_runtime2d_assets",
                                f"Locale '{tag}' file '{loc_rel}' must be listed in requiredProjectFiles")
        loc_bytes = read_dep_bytes(loc_rel)
        _locale_csv_sizes(loc_bytes, loc_rel)
        locale_payloads.append((fixed_keys.get(tag, f"locale:{tag}"), f"content/locales/{tag}.csv", loc_bytes))

    # Optional external sprite PNG (primary sprite sheet + any extra .png assets in requiredProjectFiles).
    # C12-01: Full PNG chunk/CRC-32/IHDR/IEND/zlib/unfilter validation (rejects 24B truncated & missing-IEND PNGs).
    sprite_rel = project_cfg.get("spritePng") or project_cfg.get("externalSpritePng")
    sprite_bytes: bytes | None = None
    if sprite_rel is not None:
        if not isinstance(sprite_rel, str) or sprite_rel not in deps:
            raise PipelineError(
                "04_cook_assets",
                "invalid_runtime2d_assets",
                f"spritePng '{sprite_rel}' must be listed in requiredProjectFiles",
            )
        sprite_bytes = read_dep_bytes(sprite_rel)
        _validate_png_bytes(sprite_bytes, sprite_rel)

    png_sizes: dict[str, tuple[int, int]] = {}
    extra_png_payloads: list[tuple[str, str, bytes]] = []
    for dep_name in sorted(deps):
        if dep_name.lower().endswith(".png"):
            png_bytes = read_dep_bytes(dep_name)
            png_sizes[dep_name] = _validate_png_bytes(png_bytes, dep_name)
            extra_png_payloads.append((f"png:{dep_name}", f"content/{dep_name}", png_bytes))

    if atlas_rel is not None:
        _validate_atlas_manifest(atlas_rel, atlas, png_sizes)

    # Optional data-driven VFX emitter JSON (animation clip JSON retired under ADR-0020).
    vfx_bytes: bytes | None = None
    if "vfxJson" in project_cfg or "vfxJson" in r2d_raw:
        vfx_rel = project_cfg.get("vfxJson", r2d_raw.get("vfxJson"))
        if not isinstance(vfx_rel, str) or vfx_rel not in deps:
            raise PipelineError(
                "04_cook_assets",
                "invalid_runtime2d_assets",
                f"vfxJson '{vfx_rel}' must be listed in requiredProjectFiles",
            )
        vfx_bytes = read_dep_bytes(vfx_rel)
        if len(vfx_bytes) > 256 * 1024:  # vfx::kMaxVfxJsonBytes, before the host tool reads its input.
            raise PipelineError("04_cook_assets", "invalid_runtime2d_assets",
                                f"vfxJson '{vfx_rel}' exceeds the 256 KiB emitter limit")
        vfx_text = decode_non_empty_utf8(
            vfx_rel, vfx_bytes, err_code="invalid_runtime2d_assets", label="VFX emitter JSON"
        )
        try:
            vfx_obj = json.loads(vfx_text)
        except json.JSONDecodeError as exc:
            raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"Malformed vfxJson '{vfx_rel}': {exc}") from exc
        if not isinstance(vfx_obj, dict) or not vfx_obj:
            raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"vfxJson '{vfx_rel}' must be a non-empty JSON object")
        if vfx_obj.get("schema") == 2:
            raise PipelineError("04_cook_assets", "invalid_runtime2d_assets",
                                f"vfxJson '{vfx_rel}' expects a schema 1 emitter, register schema 2 as an Effect in presentationCatalog")
        _validate_emitter_textures(vfx_rel, vfx_obj, atlas)
        _validate_vfx_emitter(vfx_rel, vfx_bytes, effect_compiler_path, env if env is not None else dict(os.environ))

    extra_data_payloads: list[tuple[str, str, bytes]] = []
    extra_ui_bytes = 0
    ui_themes_rel: str | None = None
    ui_cfg_raw = project_cfg.get("ui")
    configured_default_theme = (
        ui_cfg_raw.get("defaultTheme")
        if isinstance(ui_cfg_raw, dict) and isinstance(ui_cfg_raw.get("defaultTheme"), str)
        else None
    )
    if isinstance(ui_cfg_raw, dict) and isinstance(ui_cfg_raw.get("themesJson"), str):
        ui_themes_rel = ui_cfg_raw["themesJson"]
        if ui_themes_rel not in deps:
            raise PipelineError(
                "04_cook_assets",
                "invalid_ui_themes",
                f"ui.themesJson '{ui_themes_rel}' must be listed in requiredProjectFiles",
            )
    elif "ui/themes.json" in deps:
        ui_themes_rel = "ui/themes.json"

    if ui_themes_rel is not None:
        theme_diags = _check_ui_themes_json(
            ui_themes_rel,
            read_dep_bytes(ui_themes_rel),
            configured_default_theme=configured_default_theme,
        )
        theme_errs = [d for d in theme_diags if d["severity"] == "error"]
        if theme_errs:
            raise PipelineError(
                "04_cook_assets",
                "invalid_ui_themes",
                f"Invalid UI themes registry '{ui_themes_rel}': {theme_errs[0]['message']}",
                {"file": ui_themes_rel, "code": theme_errs[0]["code"]},
            )

    pres_catalog_effects: set[str] = set()
    pres_cat_raw = project_cfg.get("presentationCatalog")
    if isinstance(pres_cat_raw, dict) and isinstance(pres_cat_raw.get("assets"), list):
        for item in pres_cat_raw["assets"]:
            if isinstance(item, dict) and item.get("kind") == "Effect" and isinstance(item.get("path"), str):
                pres_catalog_effects.add(item["path"])
    standalone_vfx_effects: list[str] = []

    for dep_name in sorted(deps):
        low_dep = dep_name.lower()
        if low_dep.endswith(".json"):
            dep_bytes = read_dep_bytes(dep_name)
            if low_dep.endswith(".effect.json") and dep_name not in pres_catalog_effects:
                eff_diags = _check_vfx_schema2_effect(dep_name, dep_bytes)
                eff_errs = [d for d in eff_diags if d["severity"] == "error"]
                if eff_errs:
                    raise PipelineError(
                        "04_cook_assets",
                        "invalid_runtime2d_assets",
                        f"Invalid Schema-2 VFX effect '{dep_name}': {eff_errs[0]['message']}",
                        {"file": dep_name, "code": eff_errs[0]["code"]},
                    )
                standalone_vfx_effects.append(dep_name)
            extra_data_payloads.append((f"json:{dep_name}", f"content/{dep_name}", dep_bytes))
        elif low_dep.endswith((".rml", ".rcss")) and dep_name not in (rml_rel, rcss_rel):
            # UI VFS keys are exact, case-sensitive paths, bounded by UiFixedText<128>.
            if (not _web_project_path(dep_name) or not dep_name.endswith((".rml", ".rcss"))
                    or len(dep_name.encode("utf-8")) >= 128):
                raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"Invalid UI path: {dep_name!r}")
            kind = dep_name.rsplit(".", 1)[1]
            payload = read_dep_bytes(dep_name)
            extra_ui_bytes += len(payload)
            if extra_ui_bytes > 16 * 1024 * 1024 or b"\x00" in payload:
                raise PipelineError(
                    "04_cook_assets", "invalid_runtime2d_assets",
                    f"Extra UI '{dep_name}' contains NUL or exceeds the cumulative 16 MiB limit",
                )
            text = decode_non_empty_utf8(
                dep_name, payload, err_code="missing_or_empty_layout", label=f"Extra UI {kind.upper()}"
            )
            if kind == "rml" and ("<rml" not in text.lower() or "<body" not in text.lower()):
                raise PipelineError(
                    "04_cook_assets",
                    "missing_or_empty_layout",
                    f"Extra UI RML '{dep_name}' must contain valid <rml> and <body> elements",
                )
            extra_data_payloads.append((f"{kind}:{dep_name}", f"content/{dep_name}", payload))
        elif low_dep.endswith((".ttf", ".otf", ".woff2", ".woff")):
            font_bytes = read_dep_bytes(dep_name)
            if not font_bytes:
                raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", f"Font asset '{dep_name}' must not be empty")
            extra_data_payloads.append((f"font:{dep_name}", f"content/{dep_name}", font_bytes))

    # Runtime2D viewport & initial scene metadata.
    initial_level = r2d_raw.get("initialLevelId", 1)
    width = r2d_raw.get("width", 640)
    height = r2d_raw.get("height", 384)
    initial_scene = str(r2d_raw.get("initialSceneName", "stage_01"))
    if type(initial_level) is not int or not 1 <= initial_level <= 1000000:
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", "runtime2d.initialLevelId must be int in 1..1000000")
    if type(width) is not int or not 64 <= width <= 4096:
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", "runtime2d.width must be int in 64..4096")
    if type(height) is not int or not 64 <= height <= 4096:
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", "runtime2d.height must be int in 64..4096")
    if not initial_scene.strip() or len(initial_scene) > 47:
        raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", "runtime2d.initialSceneName must be 1..47 chars")
    r2d_meta: dict[str, Any] = {
        "initialLevelId": initial_level,
        "initialSceneName": initial_scene,
        **locale_meta,
        "width": width,
        "height": height,
        "scriptBackend": script_backend,
        "simulationMode": sim_mode,
        "entryScript": script_rel,
    }
    if atlas_rel is not None:
        r2d_meta["atlasManifestJson"] = atlas_rel
    if ui_themes_rel is not None:
        r2d_meta["uiThemesJson"] = ui_themes_rel
    if standalone_vfx_effects:
        r2d_meta["vfxEffects"] = standalone_vfx_effects
    if map_rel is not None:
        if exported_input_config is None:
            raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", "Failed to export project input configuration")
        r2d_meta.update(
            actionMapJson=map_rel,
            actionMapSha256=hashes[map_rel],
            actionMapCompiledSha256=exported_input_config["compiledCppSha256"],
            inputConfig=exported_input_config,
        )
    if web_script_profile == "nano-aot" and script_bytes is not None and script_rel is not None:
        r2d_meta["webScriptProfile"] = "nano-aot"
        r2d_meta["aotScriptSource"] = {
            "path": script_rel,
            "sizeBytes": len(script_bytes),
            "sha256": sha256_hex(script_bytes),
        }

    cooked: dict[str, dict[str, Any]] = {}
    items: list[tuple[str, str, bytes]] = [
        ("uiRml", "content/ui/hud.rml", rml_bytes),
        ("uiRcss", "content/ui/hud.rcss", rcss_bytes),
    ]
    if script_bytes is not None and web_script_profile != "nano-aot":
        items.insert(0, ("script", "content/scripts/main.das", script_bytes))
    if sprite_bytes is not None:
        items.append(("spritePng", "content/sprites/sprite_atlas.png", sprite_bytes))
    if vfx_bytes is not None:
        items.append(("vfxJson", "content/data/vfx_emitter.json", vfx_bytes))
    items.extend(locale_payloads)
    items.extend(extra_png_payloads)
    items.extend(extra_data_payloads)

    for key, rel_out, payload in items:
        dst = safe_join(content_dir.parent, rel_out, label=f"runtime2d asset {key}")
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_bytes(payload)
        cooked[key] = {
            "path": rel_out,
            "sizeBytes": len(payload),
            "sha256": sha256_hex(payload),
        }
    return r2d_meta, cooked, script_backend, (script_bytes if web_script_profile == "nano-aot" else None)


def _resolve_runtime2d_deps(
    target: str,
    env: dict[str, str],
    *,
    enable_dascript: bool = True,
    web_script_profile: str = "interpreter",
) -> dict[str, Path]:
    """Resolve runtime dependencies without using WASM archives for native builds."""
    base = Path("C:/AA/.temp/NovaEngine")
    rmlui = Path(env.get("RMLUI_SOURCE_DIR") or (base / "deps/rmlui-58c75153")).resolve()
    if not (rmlui / "CMakeLists.txt").is_file():
        raise PipelineError("06_compile_link", "missing_runtime2d_dependency", f"Missing RMLUI_SOURCE_DIR: {rmlui}")
    deps: dict[str, Path] = {"rmlui": rmlui}
    need_dascript_dir = enable_dascript or (target == "web" and web_script_profile == "nano-aot")
    if need_dascript_dir:
        dascript = Path(env.get("DASCRIPT_DIR") or (base / "deps/dascript-886801f9")).resolve()
        if not (dascript / "CMakeLists.txt").is_file():
            raise PipelineError("06_compile_link", "missing_runtime2d_dependency", f"Missing DASCRIPT_DIR: {dascript}")
        deps["dascript"] = dascript

    if target in NATIVE_TARGETS:
        host_exe = Path(env.get("NOVA_DASLANG_HOST", "")).resolve()
        if not host_exe.is_file():
            raise PipelineError("06_compile_link", "missing_runtime2d_dependency", "Missing NOVA_DASLANG_HOST")
        deps["das_host_exe"] = host_exe
    if target == "web":
        if web_script_profile == "nano-aot":
            host_exe = Path(
                env.get("NOVA_DASLANG_HOST") or (base / "TASK-001-01/run-20261215/native/nova_daslang_host.exe")
            ).resolve()
            nano_lib = Path(
                env.get("NOVA_DAS_NANO_ARCHIVE") or (base / "TASK-001-01/run-20261215/wasm/libnova_das_nano.a")
            ).resolve()
            if not host_exe.is_file():
                raise PipelineError("06_compile_link", "missing_runtime2d_dependency", f"Missing NOVA_DASLANG_HOST: {host_exe}")
            if not nano_lib.is_file():
                raise PipelineError("06_compile_link", "missing_runtime2d_dependency", f"Missing NOVA_DAS_NANO_ARCHIVE: {nano_lib}")
            deps["das_host_exe"] = host_exe
            deps["das_nano_archive"] = nano_lib
        elif enable_dascript:
            das_arch = Path(env.get("NOVA_DAS_ARCHIVE_DIR") or (base / "TASK-001-01/run-20261215/wasm")).resolve()
            if (das_arch / "libnova_das_full.a").is_file() and (das_arch / "libnova_das_uriparser.a").is_file():
                deps["das_wasm_archive"] = das_arch
    return deps


def _describe_delivery(
    target: str,
    compiled_entry: str | None,
    *,
    runtime_mode: str | None = None,
    dynamic_script_allowed: bool = False,
    script_backend: str = "none",
    web_script_profile: str = "interpreter",
    simulation_mode: str = "script-driven",
) -> dict[str, Any]:
    """Describe the produced files independently of the selected profile's allowed capabilities."""
    kind = "template"
    payload = None
    if compiled_entry is not None:
        kind = "web_wasm"
    if runtime_mode == "runtime-2d":
        desc: dict[str, Any] = {
            "kind": kind,
            "runtimeMode": "runtime-2d",
            "compiled": compiled_entry is not None,
            "entryPoint": compiled_entry,
            "templatePayload": payload,
            "gameplay": "runtime_2d_generic" if compiled_entry is not None else None,
            "renderBackend": "WebGL2" if kind == "web_wasm" else None,
            "scriptBackend": script_backend,
            "simulationMode": simulation_mode,
            "dynamicScriptSupported": bool(dynamic_script_allowed and script_backend == "dascript") if compiled_entry is not None else False,
            "execution": "not_run",
            "browserExecuted": False,
            "physicalDeviceExecuted": False,
        }
        if target == "web":
            desc["webScriptProfile"] = web_script_profile
        return desc
    return {
        "kind": kind,
        "compiled": compiled_entry is not None,
        "entryPoint": compiled_entry,
        "templatePayload": payload,
        "gameplay": None,
        "renderBackend": None,
        "dynamicScriptSupported": False,
        "execution": "not_run",
        "browserExecuted": False,
        "physicalDeviceExecuted": False,
    }


def _classify_artifact_role(rel_path: str) -> str:
    low = rel_path.lower()
    if low.startswith("content/") or low.startswith("subpackages/"):
        return "logic_content"
    if low.startswith("shaders/") or low in ("pso_prewarm.json", "headers.json", "project.config.json", "module.json5"):
        return "derived"
    return "shell"


NATIVE_TARGETS = ("android", "windows", "ios")


def _native_spine_lock_required(target: str, native_dir: Path | None, presentation: dict | None) -> bool:
    return (native_dir is not None and target in NATIVE_TARGETS
            and (presentation or {}).get("spine", {}).get("officialVendorAdmitted") is True)


def resolve_release_lock(
    lock: Path, pin: str, inventory_path: Path, *,
    target: str, profile: str, backend: str, abi: str,
    execution_env: dict[str, str] | None = None, runtime: bool = False,
    web_script_profile: str = "interpreter",
    official_spine: bool = False,
) -> tuple[dict[str, Any], dict[str, int], dict[str, str]]:
    """Re-measure the approved installation before export or independent package validation."""
    from .toolchain_lock import (
        ToolchainLockError, load_inventory, locked_spine_checkout, verified_build_environment, verify_toolchain_lock,
    )
    try:
        inventory = load_inventory(inventory_path)
        identity = verify_toolchain_lock(
            lock, pin, inventory, target=target, backend_type=backend, profile=profile,
            abi=abi, configuration="Release",
        )
        if official_spine:
            locked_spine_checkout(inventory)
        versions: dict[str, int] = {}
        environment: dict[str, str] = {}
        if execution_env is not None:
            environment = verified_build_environment(
                inventory, execution_env, runtime=runtime, web_script_profile=web_script_profile,
            )
        if target == "ios":
            for arg, key, value in (
                ("expected_min_ios", "NOVA_IOS_MIN_VERSION", inventory["minimumOS"]),
                ("expected_msl", "NOVA_MSL_VERSION", inventory["platform"]["msl"]),
            ):
                if not re.fullmatch(r"[1-9][0-9]{0,4}\.(?:0|[1-9][0-9]{0,2})(?:\.(?:0|[1-9][0-9]{0,2}))?", value):
                    raise ToolchainLockError(f"Invalid packed version for {key}: {value}")
                major, minor, patch = [int(x) for x in (value.split(".") + ["0"])[:3]]
                if major > 65535 or minor > 255 or patch > 255:
                    raise ToolchainLockError(f"Out of range version for {key}: {value}")
                if arg == "expected_msl" and (minor > 99 or patch):
                    raise ToolchainLockError("MSL requires major.minor with zero patch")
                versions[arg] = major << 16 | minor << 8 | patch
                if environment.get(key) and environment[key] != value:
                    raise ToolchainLockError(f"{key}: expected {value}, got {environment[key]}")
                environment[key] = value
        return identity, versions, environment
    except (OSError, ToolchainLockError) as exc:
        raise PipelineError("01_validate_config", "invalid_toolchain_lock", str(exc)) from exc


def _check_runtime_mode(requested: Any, target: str) -> None:
    if requested in ("static", "full-2d"):
        raise PipelineError(
            "01_validate_config", "retired_runtime_mode",
            f"Runtime mode '{requested}' was removed. Migrate the project to runtime-2d "
            "and provide its own UI layout, stylesheet and required content.",
            {"runtimeMode": requested, "target": target, "replacement": "runtime-2d"},
        )
    if requested is not None and requested != "runtime-2d":
        raise PipelineError(
            "01_validate_config", "unknown_runtime_mode",
            f"Unknown runtime mode '{requested}' (expected 'runtime-2d')",
            {"runtimeMode": requested, "target": target},
        )
    if requested == "runtime-2d" and target not in ("web", *NATIVE_TARGETS):
        raise PipelineError(
            "01_validate_config", "unsupported_runtime2d_target",
            f"Runtime-2D delivery is not available for {target}",
            {"target": target, "supportedTargets": ["web", *NATIVE_TARGETS]},
        )


def _check_publish_directories(**directories: Path | None) -> None:
    """Reject aliases and either direction of containment before even a recovery rename."""
    checked: dict[str, Path] = {}
    for name, directory in directories.items():
        if directory is None:
            continue
        path = Path(os.path.normcase(os.path.realpath(directory)))
        for other_name, other in checked.items():
            if path.is_relative_to(other) or other.is_relative_to(path):
                # Keep the existing CLI diagnostic for log vs. publish paths.
                code = "stage_logs_inside_output" if name == "logs" else f"{name}_dir_overlaps_{other_name}"
                raise PipelineError(
                    "01_validate_config", code,
                    f"{name} directory '{directory}' must not overlap {other_name} directory '{directories[other_name]}'",
                )
        checked[name] = path


def _restore_interrupted_publish(out_dir: Path, backup_dir: Path) -> None:
    # Before the install rename the backup is the only release. After it, the
    # output is authoritative even if the process died during backup cleanup.
    if not out_dir.exists() and backup_dir.is_dir():
        os.replace(backup_dir, out_dir)


def install_staged_directory(package: Path, out: Path, backup: Path) -> None:
    """Install on one volume. The single writer owns all three disjoint paths.

    The caller reserves an empty backup path and manages its lifetime after success.
    Keep the previous tree at its backup path if the restore itself is blocked.
    """
    if os.path.lexists(backup):
        raise FileExistsError(backup)
    had_output = out.is_dir()
    try:
        if had_output:
            os.replace(out, backup)
        os.replace(package, out)
    except BaseException:
        if had_output:
            _restore_interrupted_publish(out, backup)
        raise


def _verify_native_copy(candidate: Path, expected: str) -> None:
    index = candidate / "native_package.json"
    data = index.read_bytes()
    if index.is_symlink() or sha256_hex(data) != expected:
        raise PipelineError("09_smoke_report", "native_package_changed", "Native input metadata changed during copy")
    files = json.loads(data)["files"]
    if not files or {p.name for p in candidate.iterdir()} != set(files) | {index.name}:
        raise PipelineError("09_smoke_report", "native_package_changed", "Incomplete native input file set")
    for name, digest in files.items():
        path = candidate / name
        if path.is_symlink() or not path.is_file() or sha256_hex(path.read_bytes()) != digest:
            raise PipelineError("09_smoke_report", "native_package_changed", f"Native input changed during copy: {name}")


def _discard_candidate(candidate: Path, identity: os.stat_result) -> None:
    # The sibling "previous" may be the only copy of the old logs after a blocked restore.
    with suppress(OSError):
        if os.path.samestat(identity, candidate.stat(follow_symlinks=False)):
            shutil.rmtree(candidate, ignore_errors=True)
    with suppress(OSError):
        candidate.parent.rmdir()  # Only succeeds if no recovery files remain.


def _move_auxiliary(source: Path, destination: Path, undo: ExitStack) -> None:
    identity = source.stat(follow_symlinks=False)

    def restore() -> None:
        try:
            if (not os.path.samestat(identity, destination.stat(follow_symlinks=False))
                    or source.exists() or source.is_symlink()):
                raise FileExistsError("Auxiliary destination changed during install")
            os.rename(destination, source)
        except OSError as exc:
            raise PipelineError("09_smoke_report", "auxiliary_restore_failed",
                                f"Could not restore {source} from {destination}: {exc}") from exc

    if destination.exists() or destination.is_symlink():
        raise FileExistsError(destination)
    os.rename(source, destination)
    undo.callback(restore)


def _publish_outputs(package: Path, out: Path, backup: Path, stages: Path, logs: Path | None,
                     generated: Path | None, native: Path | None, manifest: dict[str, Any]) -> None:
    # Single writer. Auxiliary directories may be on a different volume from the package.
    with ExitStack() as scratch, ExitStack() as undo:
        def prepare(source: Path, destination: Path) -> Path:
            destination.parent.mkdir(parents=True, exist_ok=True)
            candidate = Path(tempfile.mkdtemp(prefix=".nova_aux_", dir=destination.parent)) / "candidate"
            candidate.mkdir()
            scratch.callback(_discard_candidate, candidate, candidate.stat(follow_symlinks=False))
            shutil.copytree(source, candidate, dirs_exist_ok=True)
            return candidate

        if generated is not None and native is not None:
            try:
                candidate = prepare(generated, native)
                _verify_native_copy(candidate, manifest["nativePackageSha256"])
                _move_auxiliary(candidate, native, undo)
            except OSError as exc:
                raise PipelineError("09_smoke_report", "native_package_copy_failed", str(exc)) from exc
        previous = None
        if logs is not None:
            new_logs = prepare(stages, logs)
            if logs.exists():
                if (not logs.is_dir() or logs.is_symlink()
                        or any(item.is_symlink() or not (stages / item.relative_to(logs)).exists()
                               or item.is_file() != (stages / item.relative_to(logs)).is_file()
                               for item in logs.rglob("*"))):
                    raise PipelineError("09_smoke_report", "stage_logs_invalid",
                                        f"Cannot replace unrelated files in stage log directory: {logs}")
                previous = new_logs.parent / "previous"
                _move_auxiliary(logs, previous, undo)
            _move_auxiliary(new_logs, logs, undo)
        if out.is_dir() and backup.exists():
            shutil.rmtree(backup)
        install_staged_directory(package, out, backup)
        undo.pop_all()
        if previous is not None:
            shutil.rmtree(previous, ignore_errors=True)


def run_export_pipeline(
    *,
    project_dir: Path,
    target: str,
    profile: str,
    out_dir: Path,
    templates_root: Path,
    backend: str | None = None,
    native_package_dir: Path | None = None,
    toolchain_lock: Path | None = None,
    toolchain_sha256: str | None = None,
    toolchain_inventory: Path | None = None,
    overlay_dir: Path | None = None,
    signing_key_path: Path | None = None,
    compile_native: bool = False,
    spine_vendor_dir: Path | None = None,
    runtime_mode: str | None = None,
    web_script_profile: str | None = None,
    fail_at_stage: str | None = None,
    injected_link_symbols: list[str] | None = None,
    stage_logs_dir: Path | None = None,
    baseline_api_schema_path: Path | None = None,
    cache_dir: Path | None = None,
    effect_compiler_path: Path | None = None,
) -> dict[str, Any]:
    """Execute the full 9-stage offline export pipeline with isolated staging and atomic publish."""
    # Reject retired ADR-0020 targets/profiles and unsupported requests BEFORE creating staging,
    # touching previous outputs, or probing tools.
    try:
        policy = resolve_target_policy(target, backend)
        check_retired_profile(profile)
    except ResolveError as exc:
        raise PipelineError("01_validate_config", exc.code, exc.message, exc.details) from exc
    if profile not in FEATURE_PROFILES:
        raise PipelineError("01_validate_config", "unknown_profile", f"Unknown FeatureProfile '{profile}'", {"profile": profile})
    if target not in FEATURE_PROFILES[profile]["supportedTargets"]:
        raise PipelineError(
            "01_validate_config", "empty_target_profile_intersection",
            f"Profile {profile} is not valid for {target}", {"target": target, "profile": profile},
        )
    if native_package_dir is not None:
        if target not in NATIVE_TARGETS or native_package_dir.is_symlink():
            raise PipelineError(
                "01_validate_config", "invalid_native_package_dir",
                "Native generation requires an unused directory and a native target", {"target": target},
            )
        native_package_dir = native_package_dir.resolve()
    _check_runtime_mode(runtime_mode, target)
    if web_script_profile is not None and web_script_profile not in WEB_SCRIPT_PROFILES:
        raise PipelineError(
            "01_validate_config", "unknown_web_script_profile",
            f"Unknown --web-script-profile '{web_script_profile}' (expected one of {', '.join(WEB_SCRIPT_PROFILES)})",
            {"webScriptProfile": web_script_profile, "target": target},
        )
    if web_script_profile is not None and target != "web":
        raise PipelineError(
            "01_validate_config", "unsupported_web_script_profile",
            f"--web-script-profile '{web_script_profile}' requires --target web and --runtime-mode runtime-2d "
            f"(got target='{target}', runtimeMode='{runtime_mode}')",
            {"webScriptProfile": web_script_profile, "target": target, "runtimeMode": runtime_mode},
        )
    web_script_profile = web_script_profile or "interpreter"
    if compile_native and target != "web":
        raise PipelineError(
            "01_validate_config", "unsupported_compile_target",
            f"No --compile-native implementation for {target}. Omit this flag for a template-only export.",
            {"target": target, "supportedTargets": ["web"]},
        )
    if spine_vendor_dir is not None and not compile_native:
        raise PipelineError("01_validate_config", "invalid_spine_vendor",
                            "--spine-vendor-dir requires --target web --compile-native")
    toolchain_identity: dict[str, Any] = {}
    metal_versions: dict[str, int] = {}
    env = _default_toolchain_env() if target == "web" else dict(os.environ, PYTHONDONTWRITEBYTECODE="1")

    def check_execution_lock(*, official_spine=False):
        return resolve_release_lock(
            toolchain_lock, toolchain_sha256, toolchain_inventory, target=target, profile=profile,
            backend=policy["gpuBackend"], abi=policy["abis"][0], execution_env=env,
            runtime=compile_native or native_package_dir is not None, web_script_profile=web_script_profile,
            official_spine=official_spine,
        )
    if any(value is not None for value in (toolchain_lock, toolchain_sha256, toolchain_inventory)):
        if not (toolchain_lock and toolchain_sha256 and toolchain_inventory) or len(policy["abis"]) != 1:
            raise PipelineError(
                "01_validate_config", "invalid_toolchain_lock",
                "Specify --toolchain-lock, --toolchain-sha256 and --toolchain-inventory for one ABI",
            )
        toolchain_identity, metal_versions, env = check_execution_lock()
    # Reject symlinked or non-directory publish targets BEFORE resolving or touching disk.
    raw_out_dir = Path(out_dir)
    if raw_out_dir.is_symlink():
        raise PipelineError(
            "01_validate_config",
            "output_symlink_rejected",
            f"Output directory '{raw_out_dir}' must not be a symlink",
        )
    if raw_out_dir.exists() and not raw_out_dir.is_dir():
        raise PipelineError(
            "01_validate_config",
            "output_not_directory",
            f"Output path '{raw_out_dir}' exists and is not a directory",
        )
    # Resolve optional destinations once, before recovery can change their targets.
    out_dir = raw_out_dir.resolve()
    backup_dir = out_dir.parent / f".nova_prev_{out_dir.name}"
    staging_parent = out_dir.parent / f".nova_staging_{out_dir.name}"
    if backup_dir.is_symlink() or staging_parent.is_symlink():
        raise PipelineError(
            "01_validate_config",
            "staging_symlink_rejected",
            f"Staging/backup directory for '{out_dir}' must not be a symlink",
        )
    resolved_stage_logs_dir = stage_logs_dir.resolve() if stage_logs_dir is not None else None
    resolved_cache_dir = Path(cache_dir).resolve() if cache_dir is not None else None
    resolved_project_dir = Path(project_dir).resolve()
    resolved_templates_root = Path(templates_root).resolve()
    resolved_overlay_dir = Path(overlay_dir).resolve() if overlay_dir is not None else None
    _check_publish_directories(
        output=out_dir, staging=staging_parent, backup=backup_dir,
        logs=resolved_stage_logs_dir, cache=resolved_cache_dir, native=native_package_dir,
    )
    # Never allow output/staging/backup/logs/cache to equal or contain project_dir or templates_root
    # (which would wipe source files during publish/cleanup), while allowing a strict subdirectory
    # like --project proj --out proj/dist.
    for dest_name, dest_path in (
        ("output", out_dir),
        ("staging", staging_parent),
        ("backup", backup_dir),
        ("logs", resolved_stage_logs_dir),
        ("cache", resolved_cache_dir),
    ):
        if dest_path is None:
            continue
        norm_dest = Path(os.path.normcase(os.path.realpath(dest_path)))
        for src_name, src_path in (("project", resolved_project_dir), ("templates", resolved_templates_root)):
            norm_src = Path(os.path.normcase(os.path.realpath(src_path)))
            if norm_src == norm_dest or norm_src.is_relative_to(norm_dest):
                raise PipelineError(
                    "01_validate_config",
                    f"{dest_name}_dir_overlaps_{src_name}",
                    f"{dest_name} directory '{dest_path}' must not equal or contain {src_name} directory '{src_path}'",
                )
    if resolved_overlay_dir is not None:
        # overlay_dir may intentionally equal out_dir (re-export preserving overlays) or live under project_dir,
        # but must never overlap staging/backup/logs/cache.
        _check_publish_directories(
            overlay=resolved_overlay_dir,
            staging=staging_parent,
            backup=backup_dir,
            logs=resolved_stage_logs_dir,
            cache=resolved_cache_dir,
        )
    if native_package_dir is not None:
        for source in (resolved_templates_root, resolved_project_dir, resolved_overlay_dir):
            if source is not None:
                _check_publish_directories(source=source, native=native_package_dir)

    # An explicit CLI mode must not mask a retired mode in the project manifest.
    project_dir = resolved_project_dir
    project_cfg = _load_project_config(project_dir)
    _check_runtime_mode(project_cfg.get("runtimeMode"), target)
    try:
        check_project_target(project_cfg, target, profile, policy)
    except ResolveError as exc:
        raise PipelineError("01_validate_config", exc.code, exc.message, exc.details) from exc
    if target == "web" or native_package_dir is not None:
        runtime_mode = "runtime-2d"
    else:
        runtime_mode = runtime_mode or project_cfg.get("runtimeMode")
    script_mode = "nano-aot" if runtime_mode and target in NATIVE_TARGETS else web_script_profile
    _restore_interrupted_publish(out_dir, backup_dir)
    # A hard exit between package renames can leave the new native inputs
    # installed. Recover the previous package first, but never reuse those inputs.
    if native_package_dir is not None and native_package_dir.exists():
        raise PipelineError(
            "01_validate_config", "invalid_native_package_dir",
            "Native inputs already exist. Preserve them for inspection and retry with an unused --native-package-dir",
            {"target": target},
        )
    templates_root = resolved_templates_root
    out_dir.parent.mkdir(parents=True, exist_ok=True)

    # Isolated staging directory: NEVER writes half-built packages to out_dir!
    if staging_parent.exists():
        shutil.rmtree(staging_parent)
    staging_parent.mkdir(parents=True, exist_ok=True)
    package_stage = staging_parent / "package"
    stages_dir = staging_parent / "stages"
    package_stage.mkdir(parents=True, exist_ok=True)
    stages_dir.mkdir(parents=True, exist_ok=True)

    secrets_to_redact: list[str] = []
    signing_seed: bytes | None = None
    signing_key_id = 1
    if signing_key_path is not None:
        key_data = json.loads(signing_key_path.read_text(encoding="utf-8"))
        seed_hex = str(key_data["seedHex"])
        secrets_to_redact.append(seed_hex)
        signing_seed = bytes.fromhex(seed_hex)
        signing_key_id = int(key_data.get("keyId", 1))

    stage_records: list[dict[str, Any]] = []

    def _record_stage(stage_name: str, inputs: dict[str, Any], log_lines: list[str]) -> None:
        sdir = stages_dir / stage_name
        sdir.mkdir(parents=True, exist_ok=True)
        safe_inputs = redact_structure(inputs, secrets_to_redact)
        (sdir / "input.json").write_text(json.dumps(safe_inputs, indent=2, sort_keys=True), encoding="utf-8", newline="\n")
        safe_log = redact_secrets("\n".join(log_lines) + "\n", secrets_to_redact)
        (sdir / "stage.log").write_text(safe_log, encoding="utf-8", newline="\n")
        stage_records.append({"stage": stage_name, "status": "ok"})
        if fail_at_stage == stage_name:
            raise PipelineError(stage_name, "injected_mid_stage_failure", f"Simulated interruption at stage {stage_name}")

    try:
        # ---- Stage 1: Validate config, lock SDK & PlatformPolicy ----
        _check_retired_animation_fields(project_cfg)
        try:
            runtime_cfg, ui_cfg = validate_project_runtime_ui(project_cfg)
        except ResolveError as exc:
            raise PipelineError("01_validate_config", exc.code, exc.message, exc.details) from exc
        web_simulation_mode: str | None = None
        if runtime_mode == "runtime-2d":
            web_simulation_mode = _resolve_web_simulation_mode(project_cfg)
        project_name = str(project_cfg.get("projectName", "NovaSample"))
        try:
            project_name = validate_identifier(project_name, label="projectName")
        except PathTraversalError as exc:
            raise PipelineError("01_validate_config", "path_traversal_rejected", str(exc)) from exc
        game_id = str(project_cfg.get("gameId", f"com.novaengine.{project_name.lower()}"))
        if runtime_mode == "runtime-2d":
            try:
                game_id = validate_identifier(game_id, label="gameId")
            except PathTraversalError as exc:
                raise PipelineError("01_validate_config", "invalid_project_config", str(exc)) from exc
            if game_id.endswith(".") or len(game_id.encode("utf-8")) > 63:
                raise PipelineError(
                    "01_validate_config", "invalid_project_config", f"Invalid gameId '{game_id}': trailing dot or >63B rejected"
                )
            # A path-safe identifier is not necessarily a valid Runtime2D identity.
            # Keep the original identity intact. Substitution would change saves and diagnostics.
            if (compile_native or native_package_dir is not None) and (
                not isinstance(project_cfg.get("gameId"), str)
                or not re.fullmatch(r"[A-Za-z0-9_-]{1,47}", game_id)
            ):
                raise PipelineError(
                    "01_validate_config", "invalid_project_config",
                    "Compiled Runtime2D and native build inputs require gameId to match [A-Za-z0-9_-]{1,47}",
                    {"field": "gameId", "target": target},
                )
        raw_runtime = project_cfg.get("runtime2d", {})
        async_levels = raw_runtime.get("asyncLevelLoading", False) if isinstance(raw_runtime, dict) else False
        level_fields = ("asyncLevelLoading", "scriptLevelAssets", "scriptLevelAssetsSha256")
        if (type(async_levels) is not bool or any(key in project_cfg for key in level_fields)
                or (isinstance(raw_runtime, dict) and any(key in raw_runtime for key in level_fields[1:]))
                or (async_levels and (target != "web" or runtime_mode != "runtime-2d"))):
            raise PipelineError("01_validate_config", "invalid_project_config",
                                "runtime2d.asyncLevelLoading must be a boolean for Web Runtime2D; level metadata is generated")
        validated_dep_paths = _validated_project_files(project_dir, project_cfg)
        _record_stage(
            "01_validate_config",
            {"projectName": project_name, "target": target, "profile": profile, "policyVersion": policy["policyVersion"]},
            [f"Validated project '{project_name}' for target={target} profile={profile} policy={policy['policyVersion']}"],
        )

        # ---- Stage 2: Resolve FeatureProfile dependency DAG ----
        try:
            resolved = resolve_feature_profile(target, profile, project_cfg, backend=backend)
        except ResolveError as exc:
            raise PipelineError("02_resolve_profile", exc.code, exc.message, exc.details) from exc
        if runtime_mode == "runtime-2d":
            req_rhi = policy["rhiModule"]
            if req_rhi not in resolved["enabledModules"]:
                raise PipelineError(
                    "02_resolve_profile",
                    "runtime2d_missing_rhi",
                    f"{runtime_mode} delivery for '{target}' requires module '{req_rhi}' "
                    f"(profile '{profile}' strips/forbids it)",
                    {"target": target, "profile": profile, "requiredModule": req_rhi},
                )
        _record_stage(
            "02_resolve_profile",
            {"target": target, "profile": profile, "runtimeMode": runtime_mode,
             "featureSwitches": project_cfg.get("featureSwitches", {})},
            [
                f"Enabled modules ({len(resolved['enabledModules'])}): {', '.join(resolved['enabledModules'])}",
                f"Stripped modules ({len(resolved['strippedModules'])}): {', '.join(resolved['strippedModules'])}",
            ],
        )

        # ---- Stage 3: Freeze source/content IDs & Schema hashes ----
        source_fingerprints: dict[str, str] = {}
        for rel in sorted(validated_dep_paths):
            dep_path = validated_dep_paths[rel]
            source_fingerprints[rel] = sha256_hex(dep_path.read_bytes())
        schema_hash = sha256_hex(canonical_json_bytes(project_cfg.get("schema", {"assetSchema": 1})))
        api_schema_sha256, canonical_api_schema = _resolve_api_schema_and_gate(
            project_cfg,
            project_dir,
            validated_dep_paths,
            baseline_api_schema_path=baseline_api_schema_path,
        )
        frozen_script_field_schema = (
            extract_runtime2d_script_field_schema(project_cfg, canonical_api_schema, api_schema_sha256)
            if runtime_mode == "runtime-2d"
            else {
                "hasSchema": False,
                "apiSchemaSha256": api_schema_sha256,
                "typeGuid": 0,
                "typeName": "",
                "fields": [],
                "tombstoneFieldIds": [],
            }
        )
        feature_hash = sha256_hex(canonical_json_bytes(resolved["enabledModules"]))
        template_digest = _compute_template_fingerprint(templates_root, target)
        web_game = target == "web" and compile_native
        if web_game:
            from .web_runtime import toolchain_env
            env = toolchain_env(env)
        shader_source_fingerprints: dict[str, str] = {}
        raw_shader_passes = project_cfg.get("shaderPasses")
        if isinstance(raw_shader_passes, list) and raw_shader_passes:
            for item in raw_shader_passes:
                if not isinstance(item, dict):
                    continue
                for role in ("vertex", "fragment"):
                    st = item.get(role)
                    if isinstance(st, list) and len(st) == 3 and isinstance(st[1], str) and st[1]:
                        rel = st[1]
                        if rel in shader_source_fingerprints:
                            continue
                        try:
                            sp = safe_join(project_dir, rel, label="shader source")
                            if sp.is_file() and not sp.is_symlink():
                                shader_source_fingerprints[rel] = sha256_hex(sp.read_bytes())
                        except PathTraversalError:
                            pass
        build_id = _project_build_id(
            project_cfg=project_cfg, project_name=project_name, game_id=game_id, target=target,
            profile=profile, policy=policy, toolchain_identity=toolchain_identity,
            compile_native=compile_native, native_inputs=native_package_dir is not None,
            template_digest=template_digest, shader_source_fingerprints=shader_source_fingerprints,
            runtime_mode=runtime_mode, web_script_profile=web_script_profile, schema_hash=schema_hash,
            api_schema_sha256=api_schema_sha256, feature_hash=feature_hash,
            source_fingerprints=source_fingerprints, async_levels=async_levels,
            web_simulation_mode=web_simulation_mode,
            runtime_cfg=runtime_cfg,
            ui_cfg=ui_cfg,
        )
        _record_stage(
            "03_freeze_ids",
            {
                "sources": source_fingerprints,
                "schemaHash": schema_hash,
                "apiSchemaSha256": api_schema_sha256,
                "featureHash": feature_hash,
                "templateDigest": template_digest,
            },
            [
                f"Frozen deterministic buildId={build_id} schemaHash={schema_hash[:16]} "
                f"apiSchemaSha256={api_schema_sha256[:16]} featureHash={feature_hash[:16]}"
            ],
        )

        # ---- Stage 4: Cook assets, shader prewarm table & AOT metadata ----
        build_cache_data: dict[str, Any] | None = None
        if resolved_cache_dir is not None:
            build_cache_data = _validate_and_load_build_cache(resolved_cache_dir)
        _validate_subpackage_closure(project_cfg)

        gpu_backend = resolved["capabilityTable"]["gpuBackend"]
        third_party_licenses = _build_third_party_licenses(project_cfg, resolved["enabledModules"])
        presentation_profile_meta: dict[str, Any] | None = None
        if project_cfg.get("presentationProfile") is not None:
            try:
                presentation_profile_meta = resolve_presentation_profile(
                    project_cfg,
                    target=target,
                    profile_name=profile,
                    gpu_backend=gpu_backend,
                    enabled_modules=resolved["enabledModules"],
                    third_party_licenses=third_party_licenses,
                    engine_root=Path(__file__).resolve().parents[3],
                )
            except EnhancedProfileError as exc:
                raise PipelineError("02_resolve_profile", exc.code, exc.message, exc.details) from exc
        web_vendor = None
        if web_game:
            spine = (presentation_profile_meta or {}).get("spine", {})
            required = bool(spine.get("required") or spine.get("officialVendorAdmitted"))
            if required and (spine.get("officialVendorAdmitted") is not True or signing_seed is None):
                raise PipelineError("02_resolve_profile", "invalid_spine_vendor",
                                    "Required Web Spine needs signed official Spine 4.2 admission")
            try:
                web_vendor = admitted_checkout(spine_vendor_dir, required=required, inventory=toolchain_inventory)
            except (OSError, ValueError) as exc:
                raise PipelineError("02_resolve_profile", "invalid_spine_vendor", str(exc)) from exc
        prewarm_v2_rel: str | None = None
        prewarm_v2_sha = ""
        prewarm_summary: dict[str, Any] | None = None
        project_shader_materials: list[dict[str, Any]] = []
        # A metadata-only template has no device library. Never fabricate an empty Metal/DXIL package.
        defer_library = (
            target in ("ios", "macos", "windows") and native_package_dir is None
            and not any(key in project_cfg for key in (
                "shaderPasses", "shaderPackageV2", "shaderVariants", "requiredShaderVariants",
            ))
        )
        if gpu_backend != "None" and not defer_library:
            try:
                validated_passes = validate_shader_passes_config(
                    project_cfg,
                    project_dir=project_dir,
                    target=target,
                    backend_type=gpu_backend,
                    build_id=build_id,
                )
                if "shaderPackageV2" in project_cfg:
                    raise ShaderPackageError(
                        "shader_schema", "Precompiled project payloads cannot replace the engine shader package",
                        target=target, backend_type=gpu_backend, build_id=build_id, field="shaderPackageV2",
                    )
                if gpu_backend == "Metal" and not metal_versions:
                    raise ShaderPackageError(
                        "shader_target", "A Metal library requires locked iOS and MSL versions",
                        target=target, backend_type=gpu_backend, build_id=build_id,
                    )
                if validated_passes or gpu_backend in ("D3D12", "Metal"):
                    # TD-019: Non-empty project shaderPasses are compiled via G06 and validated
                    # for exact layout digests, fixed pipeline state, and NVSH coverage across
                    # both template and compiled Web/Native Runtime2D packages.
                    prewarm_v2_obj, nvsh_files = _compile_shader_passes(
                        project_dir, staging_parent / "shader_work", target, gpu_backend, build_id, validated_passes, env,
                        metal_versions,
                    )
                else:
                    prewarm_v2_obj, nvsh_files = build_default_builtin_prewarm_v2(
                        target=target,
                        backend_type=gpu_backend,
                        build_id=build_id,
                    )
            except (ResolveError, PathTraversalError) as exc:
                code = exc.code if isinstance(exc, ResolveError) else "shader_artifact"
                details = exc.details if isinstance(exc, ResolveError) else {}
                raise PipelineError("04_cook_assets", code, str(exc), details) from exc

            prewarm_v2_rel = f"shaders/{target}/{gpu_backend}/pso_prewarm.json"
            for nvsh_rel, nvsh_bytes in sorted(nvsh_files.items()):
                nvsh_dst = safe_join(package_stage, nvsh_rel, label="nvsh bundle")
                nvsh_dst.parent.mkdir(parents=True, exist_ok=True)
                nvsh_dst.write_bytes(nvsh_bytes)
            prewarm_v2_bytes = canonical_json_v2_bytes(prewarm_v2_obj)
            prewarm_v2_dst = safe_join(package_stage, prewarm_v2_rel, label="pso_prewarm.json v2")
            prewarm_v2_dst.parent.mkdir(parents=True, exist_ok=True)
            prewarm_v2_dst.write_bytes(prewarm_v2_bytes)
            try:
                validate_pso_prewarm_v2(
                    prewarm_v2_bytes,
                    package_root=package_stage,
                    expected_target=target,
                    expected_backend=gpu_backend,
                    expected_build_id=build_id,
                    manifest_rel_path=prewarm_v2_rel, **metal_versions,
                )
                if validated_passes:
                    project_shader_materials = validate_project_shader_passes_package(
                        prewarm_v2_obj,
                        validated_passes,
                        target=target,
                        backend_type=gpu_backend,
                        build_id=build_id,
                    )
            except ShaderPackageError as exc:
                raise PipelineError("04_cook_assets", exc.code, exc.message, exc.details) from exc
            prewarm_v2_sha = sha256_hex(prewarm_v2_bytes)
            prewarm_summary = {
                "schemaVersion": 2,
                "path": prewarm_v2_rel,
                "sha256": prewarm_v2_sha,
                "target": target,
                "backendType": gpu_backend,
                "totalVariants": prewarm_v2_obj["totalVariants"],
                "programCount": len(prewarm_v2_obj["programs"]),
                "pipelineCount": len(prewarm_v2_obj["pipelines"]),
            }

        # Cook deterministic content bundles (bootstrap + nova_baker CookedBundle + optional scene subpackages)
        content_dir = package_stage / "content"
        content_dir.mkdir(parents=True, exist_ok=True)
        bootstrap: dict[str, Any] = {
            "bundleId": "bootstrap",
            "buildId": build_id,
            "projectName": project_name,
            "profile": profile,
            "apiSchemaSha256": api_schema_sha256,
            "sources": source_fingerprints,
        }
        runtime2d_assets: dict[str, dict[str, Any]] = {}
        runtime2d_meta: dict[str, Any] = {}
        runtime2d_script_backend = "none"
        runtime2d_aot_script_bytes: bytes | None = None
        static_program_manifest: dict[str, Any] | None = None
        if runtime_mode == "runtime-2d":
            runtime2d_meta, runtime2d_assets, runtime2d_script_backend, runtime2d_aot_script_bytes = _cook_runtime2d_assets(
                project_cfg,
                validated_dep_paths,
                source_fingerprints,
                content_dir,
                dynamic_script_allowed=bool(resolved["capabilityTable"]["dynamicScriptAllowed"]),
                web_script_profile=script_mode,
                effect_compiler_path=effect_compiler_path,
                env=env,
            )
            if async_levels:
                try:
                    rows = _script_level_table(project_dir, project_cfg, runtime2d_meta, package_stage, runtime2d_assets)
                except (ValueError, OSError, RecursionError) as exc:
                    raise PipelineError("04_cook_assets", "invalid_runtime2d_assets", str(exc)) from exc
                runtime2d_meta["scriptLevelAssets"] = rows
                runtime2d_meta["scriptLevelAssetsSha256"] = sha256_hex(canonical_json_bytes(rows))
            bootstrap["runtimeMode"] = "runtime-2d"
            bootstrap["gameId"] = game_id
            bootstrap["runtime2d"] = runtime2d_meta
            bootstrap["deliveryAssets"] = runtime2d_assets
            if frozen_script_field_schema["hasSchema"]:
                bootstrap["scriptFieldSchema"] = frozen_script_field_schema
            if script_mode == "nano-aot" and runtime2d_aot_script_bytes is not None:
                entry_path = str(runtime2d_meta.get("entryScript", ""))
                aot_program_id = f"{game_id}:{entry_path}"
                if not re.fullmatch(r"[A-Za-z0-9._:/-]+", aot_program_id):
                    raise PipelineError(
                        "04_cook_assets",
                        "invalid_aot_program_id",
                        f"Unsafe characters in AOT programId '{aot_program_id}'",
                        {"entryScript": entry_path, "gameId": game_id},
                    )
                static_program_manifest = {
                    "programId": aot_program_id,
                    "apiSchemaSha256": api_schema_sha256,
                    "programHash": sha256_hex(runtime2d_aot_script_bytes),
                }
                bootstrap["staticProgramManifest"] = static_program_manifest

        # Invoke nova_baker to emit multi-asset CookedBundle under content/cooked/ (excluding raw .das in nano-aot).
        baker_exclude: set[str] = set()
        if script_mode == "nano-aot" and runtime2d_meta.get("entryScript"):
            baker_exclude.add(str(runtime2d_meta["entryScript"]))
        try:
            cooked_bundle_meta = cook_project_bundle_with_nova_baker(
                project_cfg=project_cfg,
                validated_dep_paths=validated_dep_paths,
                source_fingerprints=source_fingerprints,
                staging_parent=staging_parent,
                package_stage=package_stage,
                baker_profile=(f"{target}_{gpu_backend.lower()}" if target in NATIVE_TARGETS else "web_webgl2"),
                exclude_paths=baker_exclude,
                cache_dir=resolved_cache_dir,
            )
        except BakerBridgeError as exc:
            raise PipelineError("04_cook_assets", exc.code, exc.message, exc.details) from exc
        if cooked_bundle_meta is not None:
            bootstrap["cookedBundle"] = {
                "schema": cooked_bundle_meta["schema"],
                "profile": cooked_bundle_meta["profile"],
                "manifestPath": cooked_bundle_meta["manifestPath"],
                "manifestSha256": cooked_bundle_meta["manifestSha256"],
                "tree": cooked_bundle_meta["tree"],
                "assetCount": cooked_bundle_meta["assetCount"],
            }
        presentation_catalog_meta: dict[str, Any] | None = None
        if project_cfg.get("presentationCatalog") is not None:
            try:
                presentation_catalog_meta = cook_presentation_catalog_with_nova_baker(
                    project_cfg=project_cfg,
                    validated_dep_paths=validated_dep_paths,
                    source_fingerprints=source_fingerprints,
                    staging_parent=staging_parent,
                    package_stage=package_stage,
                    baker_profile=(f"{target}_{gpu_backend.lower()}" if target in NATIVE_TARGETS else "web_webgl2"),
                    cache_dir=resolved_cache_dir,
                    presentation_profile_meta=presentation_profile_meta,
                    gpu_backend=gpu_backend,
                    target=target,
                    effect_compiler_path=effect_compiler_path,
                    env=env,
                )
            except BakerBridgeError as exc:
                raise PipelineError("04_cook_assets", exc.code, exc.message, exc.details) from exc
        raw_feature_switches = project_cfg.get("featureSwitches")
        if raw_feature_switches is not None:
            if not isinstance(raw_feature_switches, dict):
                raise PipelineError("04_cook_assets", "invalid_project_config", "'featureSwitches' must be a JSON object")
            for fs_key in ("spine", "compute"):
                if fs_key in raw_feature_switches and type(raw_feature_switches[fs_key]) is not bool:
                    raise PipelineError("04_cook_assets", "invalid_project_config", f"featureSwitches.{fs_key} must be a boolean")
            if target == "headless" and (raw_feature_switches.get("spine") or raw_feature_switches.get("compute")):
                raise PipelineError("04_cook_assets", "headless_enhanced_forbidden", "Headless target forbids Spine/Compute")
            if raw_feature_switches.get("compute") and gpu_backend in ("WebGL2", "GLES3", "None", "Null"):
                raise PipelineError(
                    "04_cook_assets",
                    "compute_unsupported_backend",
                    f"Compute cannot be enabled on target '{target}' backend '{gpu_backend}'",
                    {"target": target, "backend": gpu_backend},
                )
        presentation_features_meta: dict[str, Any] | None = None
        if (
            presentation_catalog_meta is not None
            or presentation_profile_meta is not None
            or raw_feature_switches is not None
            or project_shader_materials
        ):
            eff_spine = bool(
                (presentation_catalog_meta or {}).get("spineEnabled", False)
                or ((presentation_profile_meta or {}).get("spine") or {}).get("enabled", False)
                or (raw_feature_switches or {}).get("spine", False)
            )
            eff_compute = bool(
                (presentation_catalog_meta or {}).get("computeEnabled", False)
                or ((presentation_profile_meta or {}).get("compute") or {}).get("enabled", False)
                or (raw_feature_switches or {}).get("compute", False)
            )
            presentation_features_meta = {
                "spineEnabled": eff_spine,
                "computeEnabled": eff_compute,
                "spineRuntimeMode": (
                    presentation_profile_meta["spine"]["runtimeMode"]
                    if presentation_profile_meta is not None
                    else ("MockPrivateBridge" if eff_spine else "Disabled")
                ),
                "computeRequestedMode": (
                    presentation_profile_meta["compute"]["requestedMode"]
                    if presentation_profile_meta is not None
                    else ("Auto" if eff_compute else "CpuOnly")
                ),
                "officialSpineVendorAdmitted": (
                    bool(presentation_profile_meta["spine"]["officialVendorAdmitted"])
                    if presentation_profile_meta is not None
                    else False
                ),
            }
        if web_game:
            try:
                required = official_spine_required({
                    "presentationProfile": presentation_profile_meta or {},
                    "presentationFeatures": presentation_features_meta or {},
                    "thirdPartyLicenses": third_party_licenses,
                })
                if required != (web_vendor is not None):
                    raise ValueError("Web Spine profile changed while cooking")
                if required:
                    require_web_spine_catalog(presentation_catalog_meta)
            except ValueError as exc:
                raise PipelineError("04_cook_assets", "invalid_spine_vendor", str(exc)) from exc
        if presentation_catalog_meta is not None:
            bootstrap["presentationCatalog"] = presentation_catalog_meta
        if presentation_profile_meta is not None:
            bootstrap["presentationProfile"] = presentation_profile_meta
        if presentation_features_meta is not None:
            bootstrap["presentationFeatures"] = presentation_features_meta
        if runtime_cfg:
            bootstrap["runtime"] = runtime_cfg
        if ui_cfg:
            bootstrap["ui"] = ui_cfg
        if prewarm_summary is not None:
            bootstrap["prewarmManifest"] = prewarm_summary
        if project_shader_materials:
            bootstrap["projectShaderMaterials"] = project_shader_materials
        bootstrap_payload = canonical_json_bytes(bootstrap)
        (content_dir / "bootstrap.pak").write_bytes(bootstrap_payload)
        if resolved_cache_dir is not None and build_cache_data is not None:
            blob_rel = f"blobs/{build_id}_bootstrap.pak"
            blob_path = safe_join(resolved_cache_dir, blob_rel, label="build cache blob")
            blob_path.parent.mkdir(parents=True, exist_ok=True)
            blob_path.write_bytes(bootstrap_payload)
            build_cache_data["entries"][build_id] = {
                "blobPath": blob_rel,
                "sizeBytes": len(bootstrap_payload),
                "sha256": sha256_hex(bootstrap_payload),
            }
            _save_build_cache(resolved_cache_dir, build_cache_data)

        subpackage_table: dict[str, Any] = {
            "bootstrap": {
                "root": "content/bootstrap.pak",
                "sizeBytes": len(bootstrap_payload),
                "sha256": sha256_hex(bootstrap_payload),
                "dependencies": [],
            }
        }
        game_json_subpackages: list[dict[str, str]] = []
        for sp in sorted(project_cfg.get("subpackages", []), key=lambda x: str(x.get("name", ""))):
            try:
                sp_name = validate_identifier(str(sp.get("name", "")), label="subpackage name")
                sp_dir = safe_join(package_stage / "subpackages", sp_name, label="subpackage directory")
                sp_dir.mkdir(parents=True, exist_ok=True)
                sp_file = safe_join(sp_dir, f"{sp_name}.pak", label="subpackage file")
            except PathTraversalError as exc:
                raise PipelineError("04_cook_assets", "path_traversal_rejected", str(exc)) from exc
            sp_bytes = canonical_json_bytes({
                "bundleId": sp_name,
                "buildId": build_id,
                "assets": sorted(sp.get("assets", [])),
            })
            sp_file.write_bytes(sp_bytes)
            subpackage_table[sp_name] = {
                "root": f"subpackages/{sp_name}/{sp_name}.pak",
                "sizeBytes": len(sp_bytes),
                "sha256": sha256_hex(sp_bytes),
                "dependencies": list(sp.get("dependencies", ["bootstrap"])),
            }
            game_json_subpackages.append({"name": sp_name, "root": f"subpackages/{sp_name}"})

        _record_stage(
            "04_cook_assets",
            {
                "gpuBackend": gpu_backend,
                "subpackageNames": sorted(subpackage_table),
                "cookedBundleTree": cooked_bundle_meta["tree"] if cooked_bundle_meta else None,
                "prewarmPath": prewarm_v2_rel,
            },
            [
                f"Cooked bootstrap.pak ({len(bootstrap_payload)} bytes) and {len(game_json_subpackages)} subpackages",
                (
                    f"Invoked nova_baker -> CookedBundle tree={cooked_bundle_meta['tree'][:16]} assets={cooked_bundle_meta['assetCount']}"
                    if cooked_bundle_meta is not None
                    else "Skipped nova_baker (zero project assets declared)"
                ),
                (
                    f"Generated v2 {prewarm_v2_rel} for backend={gpu_backend} stages={prewarm_summary['totalVariants']} pipelines={prewarm_summary['pipelineCount']}"
                    if prewarm_summary is not None
                    else "Skipped graphics prewarm manifest (headless backend=None)"
                ),
            ],
        )

        # ---- Stage 5: Plan subpackages & Generate target platform project (preserving user overlays) ----
        caps = resolved["capabilityTable"]

        template_vars = {
            "PROJECT_NAME": project_name,
            "GAME_ID": game_id,
            "BUILD_ID": build_id,
            "TARGET": target,
            "PROFILE": profile,
            "RUNTIME_MODE": runtime_mode or "",
            "WEB_SCRIPT_PROFILE": web_script_profile,
            "SCRIPT_PROFILE": caps["scriptProfile"],
            "SCRIPT_BACKEND": runtime2d_script_backend,
            "PROGRAM_REPRESENTATION": caps["programRepresentation"],
            "DYNAMIC_SCRIPT_ALLOWED": "1" if caps["dynamicScriptAllowed"] else "0",
            "GPU_BACKEND": gpu_backend,
            "WASM_MODULE": f"{project_name.lower()}.wasm",
            "SHELL_DIGEST": build_id,
            "LOGIC_CONTENT_DIGEST": subpackage_table["bootstrap"]["sha256"],
            "PREWARM_DIGEST": prewarm_v2_sha,
            "PREWARM_V2_PATH": prewarm_v2_rel or "",
            "PREWARM_V2_SHA256": prewarm_v2_sha,
            "COOKED_BUNDLE_MANIFEST_PATH": cooked_bundle_meta["manifestPath"] if cooked_bundle_meta else "",
            "COOKED_BUNDLE_TREE_SHA256": cooked_bundle_meta["tree"] if cooked_bundle_meta else "",
            "API_SCHEMA_SHA256": api_schema_sha256,
            "AOT_PROGRAM_ID": static_program_manifest["programId"] if static_program_manifest else "",
            "AOT_PROGRAM_HASH": static_program_manifest["programHash"] if static_program_manifest else "",
            "SIGNING_PUBLIC_KEY": ed25519_public_key(signing_seed).hex() if signing_seed is not None else "",
            "SUBPACKAGES_JSON": json.dumps(game_json_subpackages, sort_keys=True),
            "PRESENTATION_CATALOG_PATH": presentation_catalog_meta["catalogPath"] if presentation_catalog_meta else "",
            "PRESENTATION_CATALOG_SHA256": presentation_catalog_meta["catalogSha256"] if presentation_catalog_meta else "",
            "PRESENTATION_PAYLOAD_PATH": presentation_catalog_meta["payloadPath"] if presentation_catalog_meta else "",
            "PRESENTATION_PAYLOAD_SHA256": presentation_catalog_meta["payloadSha256"] if presentation_catalog_meta else "",
            "PRESENTATION_EXPLICIT_EMPTY": "1" if (presentation_catalog_meta and presentation_catalog_meta.get("explicitEmpty")) else "0",
            "PRESENTATION_SPINE_ENABLED": "1" if (presentation_features_meta and presentation_features_meta.get("spineEnabled")) else "0",
            "PRESENTATION_SPINE_REQUIRED": "1" if (presentation_profile_meta or {}).get("spine", {}).get("required") else "0",
            "PRESENTATION_SPINE_OFFICIAL": "1" if (presentation_features_meta or {}).get("officialSpineVendorAdmitted") else "0",
            "PRESENTATION_COMPUTE_ENABLED": "1" if (presentation_features_meta and presentation_features_meta.get("computeEnabled")) else "0",
            "PRESENTATION_ACTIVE": "1" if presentation_features_meta else "0",
            "PRESENTATION_EFFECT_MODE": (presentation_features_meta or {}).get("computeRequestedMode", "Auto"),
            "PRESENTATION_PROJECT_MATERIALS": "1" if project_shader_materials else "0",
        }
        if runtime_mode == "runtime-2d":
            def _opt_asset(k: str) -> tuple[str, str, str]:
                info = runtime2d_assets.get(k)
                if not info:
                    return "", "", "0"
                return str(info["path"]), str(info["sha256"]), str(info["sizeBytes"])

            scr_p, scr_h, scr_s = _opt_asset("script")
            zh_p, zh_h, _ = _opt_asset("localeZhHans")
            en_p, en_h, _ = _opt_asset("localeEnUs")
            ht_p, ht_h, _ = _opt_asset("localeZhHant")
            spr_p, spr_h, _ = _opt_asset("spritePng")
            vfx_p, vfx_h, _ = _opt_asset("vfxJson")
            try:
                level_code = _script_level_code(
                    package_stage, runtime2d_meta, runtime2d_assets, templates_root, enabled=async_levels,
                )
                input_code = project_input_code(package_stage, runtime2d_assets, runtime2d_meta, "cfg")
                if input_code and (target == "web" or native_package_dir is not None):
                    check_input_templates(templates_root, target)
            except (OSError, ValueError) as exc:
                raise PipelineError("05_plan_generate", "invalid_runtime2d_assets", str(exc)) from exc
            sim_mode = str(runtime2d_meta["simulationMode"])
            sim_mode_enum = "SimulationMode::ScriptDriven"
            template_vars.update({
                "APPLY_SCRIPT_LEVEL_ASSETS": level_code,
                "SCRIPT_LEVEL_ASSETS_SHA256": runtime2d_meta.get("scriptLevelAssetsSha256", ""),
                "APPLY_PROJECT_INPUT_MAP": input_code,
                "PROJECT_INPUT_MAP_SHA256": runtime2d_meta.get("actionMapSha256", ""),
                "VIEWPORT_WIDTH": str(runtime2d_meta["width"]),
                "VIEWPORT_HEIGHT": str(runtime2d_meta["height"]),
                "SIMULATION_MODE": sim_mode,
                "SIMULATION_MODE_ENUM": sim_mode_enum,
                "SCRIPT_ASSET_PATH": scr_p,
                "SCRIPT_ASSET_SHA256": scr_h,
                "SCRIPT_ASSET_SIZE": scr_s,
                "UI_RML_PATH": runtime2d_assets["uiRml"]["path"],
                "UI_RML_SHA256": runtime2d_assets["uiRml"]["sha256"],
                "UI_RML_SIZE": str(runtime2d_assets["uiRml"]["sizeBytes"]),
                "UI_RCSS_PATH": runtime2d_assets["uiRcss"]["path"],
                "UI_RCSS_SHA256": runtime2d_assets["uiRcss"]["sha256"],
                "UI_RCSS_SIZE": str(runtime2d_assets["uiRcss"]["sizeBytes"]),
                "LOCALE_ZH_HANS_PATH": zh_p,
                "LOCALE_ZH_HANS_SHA256": zh_h,
                "LOCALE_EN_US_PATH": en_p,
                "LOCALE_EN_US_SHA256": en_h,
                "LOCALE_ZH_HANT_PATH": ht_p,
                "LOCALE_ZH_HANT_SHA256": ht_h,
                "SPRITE_PNG_PATH": spr_p,
                "SPRITE_PNG_SHA256": spr_h,
                "VFX_JSON_PATH": vfx_p,
                "VFX_JSON_SHA256": vfx_h,
                **(_frozen_locale_template_vars(package_stage, runtime2d_assets) if script_mode == "nano-aot" else {}),
                **build_frozen_field_schema_template_vars(frozen_script_field_schema),
            })
        try:
            tpl_result = render_template_dir(
                templates_root=templates_root,
                target=target,
                staging_dir=package_stage,
                variables=template_vars,
                overlay_dir=overlay_dir,
            )
        except (ResolveError, PathTraversalError) as exc:
            code = exc.code if isinstance(exc, ResolveError) else "path_traversal_rejected"
            details = exc.details if isinstance(exc, ResolveError) else {}
            raise PipelineError("05_plan_generate", code, str(exc), details) from exc

        # Validate target binary artifact name without EVER emitting fake ELF/.so or stub .wasm binaries.
        wasm_name = f"{project_name.lower()}.wasm"
        try:
            if target == "web":
                safe_join(package_stage, wasm_name, label="wasm artifact")
            elif target == "android":
                for abi in policy["abis"]:
                    validate_identifier(str(abi), label="android abi")
        except PathTraversalError as exc:
            raise PipelineError("05_plan_generate", "path_traversal_rejected", str(exc)) from exc

        _record_stage(
            "05_plan_generate",
            {"templateVersion": tpl_result["templateVersion"], "renderedFiles": tpl_result["renderedFiles"]},
            [
                f"Rendered template '{target}' v{tpl_result['templateVersion']} ({len(tpl_result['renderedFiles'])} files)",
                f"Preserved user overlays: {len(tpl_result['preservedOverlays'])}",
            ],
        )

        # ---- Stage 6: Compile & Link (parameterized subprocess ONLY) + symbol audit ----
        # Probe the actual executables for every build, independent of any prior export.
        probe_tools = ("em++", "cmake", "node") if toolchain_identity else ("g++", "em++", "cmake", "node")
        with ThreadPoolExecutor(max_workers=2) as pool:
            probes = {tool: pool.submit(_probe_compiler_version, tool, env, staging_parent)
                      for tool in (probe_tools if target == "web" else ())}
            toolchain_versions = {tool: probe.result() for tool, probe in probes.items()}
        env_gaps: list[dict[str, str]] = []
        if policy.get("missingEnvRecovery"):
            env_gaps.append({
                "target": target,
                "reason": "external_toolchain_or_device_unavailable_on_host",
                "recoveryCondition": str(policy["missingEnvRecovery"]),
            })

        # The resolved module DAG is a build plan, not observed linker output.
        link_map_symbols = list(injected_link_symbols or ())
        link_map_evidence = "injected_test_symbols" if injected_link_symbols else "not_collected"

        compiled_exe_rel: str | None = None
        web_compile_meta: dict[str, Any] = {}
        compile_logs: list[str] = [f"Toolchain versions: {json.dumps(toolchain_versions, sort_keys=True)}"]

        generated_dir: Path | None = None
        if native_package_dir is not None:
            from .native_runtime import generate_native_package
            if not runtime2d_aot_script_bytes:
                raise PipelineError("06_compile_link", "missing_native_script", "Native AOT requires an entry script")
            try:
                package_inputs = generate_native_package(
                    staging_parent, package_stage, runtime2d_aot_script_bytes,
                    _resolve_runtime2d_deps(target, env), templates_root,
                    env, _run_tool_argv, compile_logs, template_vars, runtime2d_assets, runtime2d_meta,
                    **metal_versions,
                )
                generated_dir = Path(package_inputs["genDir"]).resolve()
                _check_publish_directories(candidate=generated_dir, package=package_stage)
                if not generated_dir.is_relative_to(staging_parent) or not generated_dir.is_dir():
                    raise RuntimeError("Native build inputs must be generated in isolated staging")
                if any(entry.is_symlink() for entry in generated_dir.rglob("*")):
                    raise RuntimeError("Native build inputs cannot contain symbolic links")
            except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as exc:
                raise PipelineError("06_compile_link", "native_generation_failed", str(exc)) from exc
        elif web_game:
            from .web_runtime import compile_runtime2d_game
            enable_das = runtime2d_script_backend == "dascript"
            r2d_deps = _resolve_runtime2d_deps(
                "web", env, enable_dascript=enable_das, web_script_profile=web_script_profile
            )
            try:
                web_compile_meta = compile_runtime2d_game(
                    package_stage, wasm_name, env, _run_tool_argv, compile_logs, r2d_deps, template_vars,
                    templates_root=templates_root,
                    is_release=bool(caps["isRelease"]),
                    enable_dascript=enable_das,
                    web_script_profile=web_script_profile,
                    aot_script_bytes=runtime2d_aot_script_bytes,
                    spine_vendor_dir=web_vendor,
                )
                compiled_wasm_path = package_stage / wasm_name
                if not compiled_wasm_path.is_file():
                    raise RuntimeError(f"Real compiler did not emit expected WASM binary: {wasm_name}")
                compiled_wasm_head = compiled_wasm_path.read_bytes()
                if len(compiled_wasm_head) <= 64 or not compiled_wasm_head.startswith(b"\x00asm\x01\x00\x00\x00"):
                    raise RuntimeError(f"Compiled WASM binary '{wasm_name}' failed magic/size integrity check ({len(compiled_wasm_head)} B)")
                if not injected_link_symbols and web_compile_meta.get("linkMapEvidence"):
                    link_map_evidence = str(web_compile_meta["linkMapEvidence"])
            except (OSError, RuntimeError, ValueError, subprocess.TimeoutExpired) as exc:
                err_code = "web_aot_compile_failed" if "daScript Nano AOT" in str(exc) else "web_compile_failed"
                raise PipelineError("06_compile_link", err_code, str(exc)) from exc
        else:
            compile_logs.append(f"Skipped host native compilation for target={target} (compile_native={compile_native})")

        delivery = _describe_delivery(
            target,
            wasm_name if web_game else compiled_exe_rel,
            runtime_mode=runtime_mode,
            dynamic_script_allowed=bool(caps["dynamicScriptAllowed"]),
            script_backend=runtime2d_script_backend if runtime_mode == "runtime-2d" else "none",
            web_script_profile=web_script_profile,
            simulation_mode=str(runtime2d_meta["simulationMode"]) if runtime_mode == "runtime-2d" else "script-driven",
        )
        _record_stage(
            "06_compile_link",
            {"compileNative": compile_native, "compiledExecutable": compiled_exe_rel,
             "entryPoint": delivery["entryPoint"], "kind": delivery["kind"]},
            compile_logs,
        )

        # ---- Stage 7: Assemble & Sign ----
        artifact_list: list[dict[str, Any]] = []
        for entry_path in sorted(package_stage.rglob("*")):
            if entry_path.is_symlink():
                raise PipelineError(
                    "07_assemble_sign",
                    "staging_symlink_rejected",
                    f"Symlink found inside staged package: {entry_path.relative_to(package_stage).as_posix()}",
                )
        for file_path in sorted(p for p in package_stage.rglob("*") if p.is_file()):
            rel = file_path.relative_to(package_stage).as_posix()
            if rel == "build-manifest.json" or rel == ".build_stages" or rel.startswith(".build_stages/"):
                continue
            raw = file_path.read_bytes()
            root_src = f"templates/{target}/{rel}" if rel in tpl_result["renderedFiles"] else f"project:{project_name}/{rel}"
            artifact_list.append({
                "path": rel,
                "role": _classify_artifact_role(rel),
                "rootSource": root_src,
                "sizeBytes": len(raw),
                "sha256": sha256_hex(raw),
                "bundleId": "bootstrap" if rel.startswith("content/") else (
                    rel.split("/")[1] if rel.startswith("subpackages/") else "shell"
                ),
            })

        digests = compute_separate_digests(artifact_list)
        font_licenses = list(project_cfg.get("fontLicenses", [
            {"name": "DejaVuSans-Subset", "license": "Bitstream-Vera", "subsettingPermitted": True},
        ]))
        privacy_manifest = dict(project_cfg.get("privacyManifest", {
            "collectsTrackingData": False,
            "requiredReasonApis": [],
            "sdkPrivacyManifests": [],
        }))

        if generated_dir is not None:
            delivery["nativeBuildInputs"] = "locked_candidate" if toolchain_identity else "unlocked_candidate"
        manifest: dict[str, Any] = {
            "schemaVersion": 1,
            "buildId": build_id,
            "timestampUtc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
            "projectName": project_name,
            "gameId": game_id,
            "channel": str(project_cfg.get("channel", "local-dev")),
            "target": target,
            "profile": profile,
            **toolchain_identity,
            **({"nativePackageSha256": sha256_hex((generated_dir / "native_package.json").read_bytes())}
               if generated_dir is not None else {}),
            "engineABI": 1,
            "schemaHash": schema_hash,
            "apiSchemaSha256": api_schema_sha256,
            "featureHash": feature_hash,
            **({"staticProgramManifest": static_program_manifest} if static_program_manifest is not None else {}),
            "shellDigest": digests["shellDigest"],
            "logicContentDigest": digests["logicContentDigest"],
            "derivedDigest": digests["derivedDigest"],
            "enabledModules": resolved["enabledModules"],
            "capabilityTableScope": "profile_policy",
            "delivery": delivery,
            "linkMapEvidence": link_map_evidence,
            **({"runtimeMode": runtime_mode} if runtime_mode is not None else {}),
            **({"runtime": runtime_cfg} if runtime_cfg else {}),
            **({"ui": ui_cfg} if ui_cfg else {}),
            **({"inputConfig": runtime2d_meta["inputConfig"]}
               if runtime_mode == "runtime-2d" and runtime2d_meta.get("inputConfig") is not None else {}),
            **({"scriptBackend": runtime2d_script_backend} if runtime_mode == "runtime-2d" else {}),
            **({"webScriptProfile": web_script_profile} if target == "web" and runtime_mode == "runtime-2d" else {}),
            "strippedModules": resolved["strippedModules"],
            "allowlist": resolved["allowlist"],
            "capabilityTable": resolved["capabilityTable"],
            "linkMapSymbols": sorted(link_map_symbols),
            "subpackages": subpackage_table,
            **({"cookedBundle": cooked_bundle_meta} if cooked_bundle_meta is not None else {}),
            **({"presentationCatalog": presentation_catalog_meta} if presentation_catalog_meta is not None else {}),
            **({"presentationProfile": presentation_profile_meta} if presentation_profile_meta is not None else {}),
            **({"presentationFeatures": presentation_features_meta} if presentation_features_meta is not None else {}),
            **({"prewarmManifest": prewarm_summary} if prewarm_summary is not None else {}),
            **({"projectShaderMaterials": project_shader_materials} if project_shader_materials else {}),
            "artifacts": artifact_list,
            "thirdPartyLicenses": third_party_licenses,
            "fontLicenses": font_licenses,
            "privacyManifest": privacy_manifest,
            "sbom": {
                "format": "nova-sbom-v1",
                "components": [{"name": m, "type": "engine-module"} for m in resolved["enabledModules"]],
            },
            "toolchainVersions": toolchain_versions,
            "environmentGaps": env_gaps,
            "channelReview": dict(project_cfg.get("channelReview", {
                "status": "pending_manual_review",
                "reviewer": None,
                "policyDate": "2026-12-15",
            })),
            "smokeResult": {
                "status": "not_run",
                "physicalDeviceExecuted": False,
                "detail": "pending stage 09",
            },
        }

        web_budget: dict[str, Any] | None = None
        if target == "web":
            web_budget = _compute_web_brotli_budget(package_stage, artifact_list, wasm_name,
                                                    env if toolchain_identity else None)
            manifest["webBudget"] = web_budget
            manifest["wasmRawBytes"] = web_budget["wasmRawBytes"]
            manifest["wasmBrotliBytes"] = web_budget["wasmBrotliBytes"]
            manifest["jsGlueBrotliBytes"] = web_budget["jsGlueBrotliBytes"]
            manifest["assetsBrotliBytes"] = web_budget["assetsBrotliBytes"]
            manifest["firstLoadTotalBrotliBytes"] = web_budget["firstLoadTotalBrotliBytes"]
            if web_compile_meta.get("spineVendor"):
                manifest["webSpineVendor"] = web_compile_meta["spineVendor"]
            if web_compile_meta.get("linkerMapAudit"):
                manifest["webLinkMapAudit"] = web_compile_meta["linkerMapAudit"]
            if web_compile_meta.get("aotCodegen"):
                manifest["webAotCodegen"] = web_compile_meta["aotCodegen"]
            if web_compile_meta.get("inputMap"):
                manifest["webInputMap"] = web_compile_meta["inputMap"]

        if target in ("macos", "ios"):
            manifest["appleCapabilities"] = {
                "gpuBackend": "Metal",
                "scriptExecution": "daScript_AOT_Static" if target == "ios" else caps["scriptProfile"],
                "jitAllowed": False,
                "strictlyNoJit": target == "ios",
                "architectures": list(policy["abis"]),
                "signingEnvironmentPresent": False,
                "xcodePresent": False,
            }

        # Write smokeResult before signing if we'll run smoke in stage 9, or update signature after smoke.
        # Stage 7 signs the unsigned artifact manifest; smokeResult is finalized in Stage 9 and re-signed cleanly.
        signing_block: dict[str, Any] = {"signed": False, "algorithm": "Ed25519", "keyId": None}
        if signing_seed is not None:
            pub_bytes = ed25519_public_key(signing_seed)
            signing_block = {
                "signed": True,
                "algorithm": "Ed25519",
                "keyId": signing_key_id,
                "publicKeyHex": pub_bytes.hex(),
            }
            manifest["signing"] = dict(signing_block)
            sig = ed25519_sign(signing_seed, canonical_json_bytes(manifest))
            manifest["signing"]["signatureHex"] = sig.hex()
        else:
            manifest["signing"] = signing_block

        manifest_stage_path = package_stage / "build-manifest.json"

        def write_manifest() -> None:
            data = json.dumps(manifest, indent=2, sort_keys=True, allow_nan=False).encode("utf-8")
            manifest_stage_path.write_bytes(data)

        write_manifest()
        _record_stage(
            "07_assemble_sign",
            {"artifactCount": len(artifact_list), "signed": signing_seed is not None, "keyId": signing_key_id},
            [
                f"Assembled {len(artifact_list)} artifacts; shellDigest={digests['shellDigest'][:16]} "
                f"logicContentDigest={digests['logicContentDigest'][:16]} derivedDigest={digests['derivedDigest'][:16]}",
                f"Signing active={signing_seed is not None} (private key material redacted)",
            ],
        )

        # ---- Stage 8: Validate artifacts, dev-tool leakage, ABI & licenses ----
        validation = validate_manifest(manifest_stage_path, strict_licenses=False, **metal_versions)
        if not validation["ok"]:
            raise PipelineError(
                "08_validate_artifacts",
                "manifest_validation_failed",
                "; ".join(validation["errors"]),
                {"errors": validation["errors"]},
            )
        _record_stage(
            "08_validate_artifacts",
            {"manifestPath": "build-manifest.json"},
            [f"Validation PASSED: artifacts={validation['artifactCount']} signatureVerified={validation['signatureVerified']}"],
        )

        # ---- Stage 9: Smoke Test & Atomic Publish ----
        smoke_logs: list[str] = []
        if web_game:
            try:
                from .web_runtime import smoke_runtime2d_game
                detail = smoke_runtime2d_game(package_stage, wasm_name, env, _run_tool_argv)
            except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
                raise PipelineError("09_smoke_report", "web_smoke_failed", str(exc)) from exc
            smoke_logs.append(detail)
            delivery["execution"] = "node_wasm"
            manifest["smokeResult"] = {"status": "passed_node_wasm", "physicalDeviceExecuted": False, "detail": detail}
        else:
            manifest["smokeResult"] = {
                "status": "blocked_missing_external_device" if policy.get("requiresPhysicalDeviceOutsideHost") else "not_run",
                "physicalDeviceExecuted": False,
                "detail": "Template only. No game runtime compiled or executed.",
            }
            smoke_logs.append(f"Smoke status={manifest['smokeResult']['status']}: {manifest['smokeResult']['detail']}")

        # Re-sign after final smokeResult update so signature stays 100% valid on disk!
        if signing_seed is not None:
            manifest["signing"] = {k: v for k, v in manifest["signing"].items() if k != "signatureHex"}
            sig = ed25519_sign(signing_seed, canonical_json_bytes(manifest))
            manifest["signing"]["signatureHex"] = sig.hex()
        write_manifest()

        _record_stage("09_smoke_report", {"smokeStatus": manifest["smokeResult"]["status"]}, smoke_logs)
        # Fail before copying or publishing outputs if the source, installed
        # bytes or the selected tool paths drifted while the build was running.
        if web_vendor is not None:
            try:
                if admitted_checkout(spine_vendor_dir, required=True, inventory=toolchain_inventory) != web_vendor:
                    raise ValueError("Spine checkout changed during Web export")
            except (OSError, ValueError) as exc:
                raise PipelineError("09_smoke_report", "invalid_spine_vendor", str(exc)) from exc
        official_spine = web_vendor is not None or _native_spine_lock_required(
            target, native_package_dir, presentation_profile_meta,
        )
        if toolchain_identity and check_execution_lock(official_spine=official_spine) != (toolchain_identity, metal_versions, env):
            raise PipelineError("09_smoke_report", "invalid_toolchain_lock", "Execution inputs changed during export")

        if _compute_template_fingerprint(templates_root, target) != template_digest:
            raise PipelineError("09_smoke_report", "source_changed", "Template inputs changed during export")
        staged_bytes = sum(p.stat().st_size for p in package_stage.rglob("*") if p.is_file())
        _check_publish_disk_space(out_dir.parent, staged_bytes)
        _publish_outputs(package_stage, out_dir, backup_dir, stages_dir, resolved_stage_logs_dir,
                         generated_dir, native_package_dir, manifest)
        # The install is committed. A busy backup can be cleaned next time.
        shutil.rmtree(backup_dir, ignore_errors=True)
        shutil.rmtree(staging_parent, ignore_errors=True)

        return {
            "ok": True,
            "buildId": build_id,
            "target": target,
            "profile": profile,
            "backend": gpu_backend,
            "outDir": str(out_dir),
            **({"nativeCandidateDir": str(native_package_dir)} if generated_dir is not None else {}),
            "manifestPath": str(out_dir / "build-manifest.json"),
            "apiSchemaSha256": api_schema_sha256,
            "shellDigest": digests["shellDigest"],
            "logicContentDigest": digests["logicContentDigest"],
            "derivedDigest": digests["derivedDigest"],
            "stagesCompleted": len(stage_records),
            "delivery": delivery,
            "smokeResult": manifest["smokeResult"],
            **({"webBudget": web_budget} if web_budget is not None else {}),
        }
    except BaseException:
        # Preserve redacted stage evidence without exposing an uncommitted signed manifest.
        (package_stage / "build-manifest.json").unlink(missing_ok=True)
        raise


# ---------------------------------------------------------------------------
# C25 Fast Preflight Check (`nova_build.py check --project <dir> [--json]`)
# ---------------------------------------------------------------------------

_CHECK_CATEGORIES = ("manifest", "paths", "script", "locales", "vfx")
_VFX_SCHEMA2_CLOCKS = frozenset({"visual", "simulation"})
_VFX_SCHEMA2_MODES = frozenset({"auto", "cpu", "gpu"})
_VFX_SCHEMA2_RECOVERIES = frozenset({"continuous", "reset", "discard"})
_VFX_SCHEMA2_SPACES = frozenset({"local", "world"})
_VFX_SCHEMA2_OUTPUT_KINDS = frozenset({"quad", "trail", "ribbon", "mesh", "sprite"})
_HEX16_LOWER_RE = re.compile(r"^[0-9a-f]{16}$")


def _find_json_key_line(raw_text: str, key: str) -> int | None:
    """Return 1-based line number of the first occurrence of JSON key `"<key>":`."""
    pattern = re.compile(rf'"{re.escape(key)}"\s*:')
    for idx, line in enumerate(raw_text.splitlines(), start=1):
        if pattern.search(line):
            return idx
    return None


def _find_json_string_line(raw_text: str, value: str) -> int | None:
    """Return 1-based line number of the first occurrence of JSON string literal `"<value>"`."""
    encoded = json.dumps(value)
    for idx, line in enumerate(raw_text.splitlines(), start=1):
        if encoded in line or value in line:
            return idx
    return None


def _make_diagnostic(
    *,
    severity: str,
    category: str,
    code: str,
    file: str,
    message: str,
    line: int | None = None,
    column: int | None = None,
    hint: str | None = None,
) -> dict[str, Any]:
    return {
        "severity": severity,
        "category": category,
        "code": code,
        "file": file,
        "line": line,
        "column": column,
        "message": message,
        "hint": hint,
    }


def _check_dascript_syntax_and_entry(script_rel: str, text: str) -> list[dict[str, Any]]:
    """Fast lexical/structural daScript syntax & entry check with exact file/line/column diagnostics."""
    diags: list[dict[str, Any]] = []
    n = len(text)
    i = 0
    line = 1
    col = 1
    stack: list[tuple[str, int, int]] = []
    matching = {")": "(", "]": "[", "}": "{"}
    closers = {"(": ")", "[": "]", "{": "}"}

    while i < n:
        ch = text[i]
        if ch == "\n":
            line += 1
            col = 1
            i += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            i += 2
            col += 2
            while i < n and text[i] != "\n":
                i += 1
                col += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "*":
            start_line, start_col = line, col
            depth = 1
            i += 2
            col += 2
            while i < n and depth > 0:
                if text[i] == "/" and i + 1 < n and text[i + 1] == "*":
                    depth += 1
                    i += 2
                    col += 2
                elif text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                    depth -= 1
                    i += 2
                    col += 2
                elif text[i] == "\n":
                    line += 1
                    col = 1
                    i += 1
                else:
                    i += 1
                    col += 1
            if depth > 0:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="script",
                    code="unterminated_block_comment",
                    file=script_rel,
                    line=start_line,
                    column=start_col,
                    message="Unterminated block comment '/* ... */'",
                    hint="Close the block comment with '*/'.",
                ))
            continue
        if ch in ('"', "'"):
            quote = ch
            start_line, start_col = line, col
            i += 1
            col += 1
            closed = False
            while i < n:
                c = text[i]
                if c == "\\":
                    i += 2
                    col += 2
                    continue
                if c == quote:
                    closed = True
                    i += 1
                    col += 1
                    break
                if c == "\n":
                    break
                i += 1
                col += 1
            if not closed:
                literal_kind = "string" if quote == '"' else "character"
                diags.append(_make_diagnostic(
                    severity="error",
                    category="script",
                    code="unterminated_string_literal",
                    file=script_rel,
                    line=start_line,
                    column=start_col,
                    message=f"Unterminated {literal_kind} literal",
                    hint=f"Close the literal with {quote} before the end of the line.",
                ))
            continue
        if ch in ("(", "[", "{"):
            stack.append((ch, line, col))
        elif ch in (")", "]", "}"):
            if not stack:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="script",
                    code="unmatched_closing_delimiter",
                    file=script_rel,
                    line=line,
                    column=col,
                    message=f"Unexpected closing '{ch}' without matching '{matching[ch]}'",
                ))
            elif stack[-1][0] != matching[ch]:
                open_ch, open_line, open_col = stack[-1]
                diags.append(_make_diagnostic(
                    severity="error",
                    category="script",
                    code="mismatched_delimiter",
                    file=script_rel,
                    line=line,
                    column=col,
                    message=(
                        f"Mismatched delimiter '{ch}'; expected '{closers[open_ch]}' "
                        f"to close '{open_ch}' opened at line {open_line}, column {open_col}"
                    ),
                ))
                stack.pop()
            else:
                stack.pop()
        i += 1
        col += 1

    for open_ch, open_line, open_col in stack:
        diags.append(_make_diagnostic(
            severity="error",
            category="script",
            code="unclosed_delimiter",
            file=script_rel,
            line=open_line,
            column=open_col,
            message=f"Unclosed '{open_ch}' (missing matching '{closers[open_ch]}')",
        ))

    # Strip comments line-by-line for entry function checks while keeping line numbers.
    has_any_def = False
    has_on_step = False
    has_on_reset = False
    has_require_runtime2d = False
    for line_no, raw_line in enumerate(text.splitlines(), start=1):
        stripped = re.sub(r"//.*$", "", raw_line).strip()
        if re.match(r"^require\s+nova_runtime2d\b", stripped):
            has_require_runtime2d = True
        if re.match(r"^def\b", stripped):
            if not re.match(r"^def\s+[A-Za-z_]\w*\s*\(", stripped):
                diags.append(_make_diagnostic(
                    severity="error",
                    category="script",
                    code="malformed_def_signature",
                    file=script_rel,
                    line=line_no,
                    column=1,
                    message=f"Malformed daScript function declaration: {stripped!r}",
                    hint="Use 'def <name>(...)' syntax.",
                ))
            else:
                has_any_def = True
                if re.match(r"^def\s+on_step\s*\(", stripped):
                    has_on_step = True
                if re.match(r"^def\s+on_reset\s*\(", stripped):
                    has_on_reset = True

    if not has_any_def:
        diags.append(_make_diagnostic(
            severity="error",
            category="script",
            code="missing_script_function",
            file=script_rel,
            line=1,
            column=1,
            message=f"daScript entry '{script_rel}' must define at least one 'def <fn>(...)' function",
        ))
    if not has_on_step:
        diags.append(_make_diagnostic(
            severity="error",
            category="script",
            code="missing_on_step_entry",
            file=script_rel,
            line=1,
            column=1,
            message=f"script-driven entryScript '{script_rel}' must export 'def on_step(...)'",
            hint="Add '[export]\\ndef on_step(var world : Runtime2DWorldCtx) { ... }'.",
        ))
    if not has_on_reset:
        diags.append(_make_diagnostic(
            severity="warning",
            category="script",
            code="missing_on_reset_entry",
            file=script_rel,
            line=1,
            column=1,
            message=f"entryScript '{script_rel}' does not define 'def on_reset(...)'",
            hint="Define '[export] def on_reset(...)' to initialize deterministic starting state.",
        ))
    if not has_require_runtime2d:
        diags.append(_make_diagnostic(
            severity="warning",
            category="script",
            code="missing_runtime2d_require",
            file=script_rel,
            line=1,
            column=1,
            message=f"entryScript '{script_rel}' does not declare 'require nova_runtime2d'",
        ))
    return diags


def _check_locale_csv_diagnostics(rel: str, payload: bytes) -> tuple[list[dict[str, Any]], set[str]]:
    """Line-accurate CSV validation matching _locale_csv_sizes."""
    diags: list[dict[str, Any]] = []
    keys: set[str] = set()
    if not payload or len(payload) > 16 * 1024 * 1024 or b"\0" in payload:
        diags.append(_make_diagnostic(
            severity="error",
            category="locales",
            code="invalid_locale_csv",
            file=rel,
            line=1,
            message="Locale CSV must be non-empty, NUL-free, and at most 16 MiB",
        ))
        return diags, keys
    try:
        decoded = payload.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="locales",
            code="invalid_locale_utf8",
            file=rel,
            line=1,
            message=f"Locale CSV is not valid UTF-8 at byte {exc.start}: {exc.reason}",
        ))
        return diags, keys

    rows = csv.reader(io.StringIO(decoded, newline=None), strict=True)
    first = True
    try:
        for row in rows:
            line_no = rows.line_num
            if not row:
                continue
            if not 2 <= len(row) <= 4:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="locales",
                    code="invalid_locale_row",
                    file=rel,
                    line=line_no,
                    message=f"Expected 2..4 columns in locale CSV, got {len(row)}",
                ))
                continue
            is_header = first and row[:2] == ["key", "text"]
            first = False
            if is_header:
                continue
            key_str = row[0]
            key_bytes = key_str.encode("utf-8")
            if not re.fullmatch(rb"[A-Za-z0-9._:\-\x80-\xff]{1,96}", key_bytes):
                diags.append(_make_diagnostic(
                    severity="error",
                    category="locales",
                    code="invalid_locale_key",
                    file=rel,
                    line=line_no,
                    message=f"Invalid locale key {key_str!r}",
                ))
                continue
            if key_str in keys:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="locales",
                    code="duplicate_locale_key",
                    file=rel,
                    line=line_no,
                    message=f"Duplicate locale key {key_str!r}",
                ))
                continue
            if len(row[1].encode("utf-8")) > 1024:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="locales",
                    code="locale_text_too_long",
                    file=rel,
                    line=line_no,
                    message=f"Translation for key {key_str!r} exceeds 1024 UTF-8 bytes",
                ))
            if len(row) == 4 and len(row[3].encode("utf-8")) > 256:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="locales",
                    code="locale_note_too_long",
                    file=rel,
                    line=line_no,
                    message=f"Note for key {key_str!r} exceeds 256 UTF-8 bytes",
                ))
            keys.add(key_str)
            if len(keys) > 4096:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="locales",
                    code="locale_too_many_entries",
                    file=rel,
                    line=line_no,
                    message="Locale CSV exceeds 4096 entries",
                ))
                break
    except csv.Error as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="locales",
            code="malformed_locale_csv",
            file=rel,
            line=rows.line_num or 1,
            message=f"CSV parse error: {exc}",
        ))
    if first and not diags:
        diags.append(_make_diagnostic(
            severity="error",
            category="locales",
            code="empty_locale_csv",
            file=rel,
            line=1,
            message="Locale CSV contains no records or header",
        ))
    return diags, keys


_BUILTIN_UI_THEMES = frozenset({"default", "dark", "nova-dark", "high_contrast"})
_UI_THEME_ID_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")
_HEX_COLOR_RE = re.compile(r"^#(?:[0-9a-fA-F]{6}|[0-9a-fA-F]{8})$")
_UI_THEME_TOKEN_KINDS = frozenset({"color", "spacing", "spacingPx", "fontScale", "font_scale"})


def _is_number(val: Any) -> bool:
    return isinstance(val, (int, float)) and not isinstance(val, bool)


def _check_ui_themes_json(
    rel: str,
    raw_bytes: bytes,
    *,
    configured_default_theme: str | None = None,
) -> list[dict[str, Any]]:
    """Validate a project multi-theme token file (ui/themes.json) matching runtime_app_ui_assets.cpp."""
    diags: list[dict[str, Any]] = []
    if not raw_bytes or len(raw_bytes) > 512 * 1024:
        diags.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="invalid_ui_themes_size",
            file=rel,
            line=1,
            message=f"UI themes JSON '{rel}' must be non-empty and at most 512 KiB",
        ))
        return diags
    try:
        raw_text = raw_bytes.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="invalid_ui_themes_utf8",
            file=rel,
            line=1,
            message=f"UI themes JSON '{rel}' is not valid UTF-8: {exc}",
        ))
        return diags
    try:
        obj = json.loads(
            raw_text,
            parse_constant=_reject_json_constant,
            object_pairs_hook=_reject_duplicate_json_keys,
        )
    except json.JSONDecodeError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="malformed_ui_themes_json",
            file=rel,
            line=exc.lineno,
            column=exc.colno,
            message=f"Malformed UI themes JSON: {exc.msg}",
        ))
        return diags
    except ValueError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="malformed_ui_themes_json",
            file=rel,
            line=1,
            message=f"Invalid UI themes JSON: {exc}",
        ))
        return diags

    if not isinstance(obj, dict):
        diags.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="invalid_ui_themes",
            file=rel,
            line=1,
            message="UI themes JSON root must be an object",
        ))
        return diags

    themes = obj.get("themes")
    if not isinstance(themes, list) or not themes:
        diags.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="invalid_ui_themes_list",
            file=rel,
            line=_find_json_key_line(raw_text, "themes") or 1,
            message="UI themes JSON must define a non-empty 'themes' array",
        ))
        return diags

    declared_ids: set[str] = set()
    for idx, entry in enumerate(themes):
        if not isinstance(entry, dict):
            diags.append(_make_diagnostic(
                severity="error",
                category="manifest",
                code="invalid_ui_theme_entry",
                file=rel,
                line=_find_json_key_line(raw_text, "themes") or 1,
                message=f"themes[{idx}] must be a JSON object",
            ))
            continue
        tid = entry.get("id") if "id" in entry else entry.get("themeId")
        if not isinstance(tid, str) or not _UI_THEME_ID_RE.fullmatch(tid) or ".." in tid:
            diags.append(_make_diagnostic(
                severity="error",
                category="manifest",
                code="invalid_ui_theme_id",
                file=rel,
                line=_find_json_key_line(raw_text, "id") or 1,
                message=f"themes[{idx}].id must match ^[A-Za-z0-9][A-Za-z0-9._-]{{0,63}}$ without '..', got {tid!r}",
            ))
            continue
        if tid in declared_ids:
            diags.append(_make_diagnostic(
                severity="error",
                category="manifest",
                code="duplicate_ui_theme_id",
                file=rel,
                line=_find_json_string_line(raw_text, tid) or 1,
                message=f"Duplicate theme id '{tid}' in '{rel}'",
            ))
            continue
        declared_ids.add(tid)

        tokens = entry.get("tokens")
        if tokens is not None:
            if not isinstance(tokens, list):
                diags.append(_make_diagnostic(
                    severity="error",
                    category="manifest",
                    code="invalid_ui_theme_tokens",
                    file=rel,
                    line=_find_json_key_line(raw_text, "tokens") or 1,
                    message=f"themes[{idx}].tokens must be an array",
                ))
                continue
            for tidx, tok in enumerate(tokens):
                if not isinstance(tok, dict):
                    diags.append(_make_diagnostic(
                        severity="error",
                        category="manifest",
                        code="invalid_ui_theme_token",
                        file=rel,
                        line=1,
                        message=f"themes[{idx}].tokens[{tidx}] must be an object",
                    ))
                    continue
                tname = tok.get("name")
                if not isinstance(tname, str) or not tname or len(tname.encode("utf-8")) >= 64:
                    diags.append(_make_diagnostic(
                        severity="error",
                        category="manifest",
                        code="invalid_ui_theme_token_name",
                        file=rel,
                        line=1,
                        message=f"themes[{idx}].tokens[{tidx}].name must be a non-empty string (<64 UTF-8 bytes)",
                    ))
                    continue
                tkind = tok.get("kind") or tok.get("type")
                if tkind is None:
                    tkind = "color" if (isinstance(tok.get("value"), str) or "r" in tok) else "spacing"
                if tkind not in _UI_THEME_TOKEN_KINDS:
                    diags.append(_make_diagnostic(
                        severity="error",
                        category="manifest",
                        code="invalid_ui_theme_token_kind",
                        file=rel,
                        line=_find_json_string_line(raw_text, tname) or 1,
                        message=f"themes[{idx}].tokens[{tidx}] ({tname}) has unsupported kind {tkind!r}",
                    ))
                    continue
                if tkind == "color":
                    val = tok.get("value")
                    if isinstance(val, str):
                        if not _HEX_COLOR_RE.fullmatch(val):
                            diags.append(_make_diagnostic(
                                severity="error",
                                category="manifest",
                                code="invalid_ui_theme_color",
                                file=rel,
                                line=_find_json_string_line(raw_text, tname) or 1,
                                message=f"themes[{idx}].tokens[{tidx}] ({tname}) color must be #RRGGBB or #RRGGBBAA, got {val!r}",
                            ))
                    elif all(_is_number(tok.get(c)) and 0.0 <= float(tok[c]) <= 255.0 for c in ("r", "g", "b")):
                        if "a" in tok and not (_is_number(tok["a"]) and 0.0 <= float(tok["a"]) <= 255.0):
                            diags.append(_make_diagnostic(
                                severity="error",
                                category="manifest",
                                code="invalid_ui_theme_color",
                                file=rel,
                                line=_find_json_string_line(raw_text, tname) or 1,
                                message=f"themes[{idx}].tokens[{tidx}] ({tname}) alpha channel must be in 0..255",
                            ))
                    else:
                        diags.append(_make_diagnostic(
                            severity="error",
                            category="manifest",
                            code="invalid_ui_theme_color",
                            file=rel,
                            line=_find_json_string_line(raw_text, tname) or 1,
                            message=f"themes[{idx}].tokens[{tidx}] ({tname}) requires hex 'value' or numeric r/g/b in 0..255",
                        ))
                else:
                    val = tok.get("value")
                    if not _is_number(val):
                        diags.append(_make_diagnostic(
                            severity="error",
                            category="manifest",
                            code="invalid_ui_theme_token_value",
                            file=rel,
                            line=_find_json_string_line(raw_text, tname) or 1,
                            message=f"themes[{idx}].tokens[{tidx}] ({tname}) requires a numeric 'value'",
                        ))

    known_themes = declared_ids | _BUILTIN_UI_THEMES
    file_default = obj.get("defaultTheme")
    if file_default is not None:
        if not isinstance(file_default, str) or not _UI_THEME_ID_RE.fullmatch(file_default) or ".." in file_default:
            diags.append(_make_diagnostic(
                severity="error",
                category="manifest",
                code="invalid_ui_theme",
                file=rel,
                line=_find_json_key_line(raw_text, "defaultTheme") or 1,
                message=f"defaultTheme in '{rel}' is invalid: {file_default!r}",
            ))
        elif declared_ids and file_default not in known_themes:
            diags.append(_make_diagnostic(
                severity="error",
                category="manifest",
                code="unknown_ui_default_theme",
                file=rel,
                line=_find_json_key_line(raw_text, "defaultTheme") or 1,
                message=f"defaultTheme '{file_default}' is not declared in '{rel}' or built-in themes",
            ))

    if configured_default_theme and declared_ids and configured_default_theme not in known_themes:
        diags.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="unknown_ui_default_theme",
            file=rel,
            line=1,
            message=f"Project ui.defaultTheme '{configured_default_theme}' is not declared in '{rel}' or built-in themes",
        ))
    return diags


def _check_vfx_schema2_effect(rel: str, raw_bytes: bytes) -> list[dict[str, Any]]:
    """Validate a Schema-2 VFX effect JSON document with exact file/line diagnostics."""
    diags: list[dict[str, Any]] = []
    if not raw_bytes or len(raw_bytes) > 1024 * 1024:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_effect_size",
            file=rel,
            line=1,
            message=f"Effect JSON '{rel}' must be non-empty and at most 1 MiB",
        ))
        return diags
    try:
        raw_text = raw_bytes.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_effect_utf8",
            file=rel,
            line=1,
            message=f"Effect JSON '{rel}' is not valid UTF-8: {exc}",
        ))
        return diags
    try:
        obj = json.loads(
            raw_text,
            parse_constant=_reject_json_constant,
            object_pairs_hook=_reject_duplicate_json_keys,
        )
    except json.JSONDecodeError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="malformed_effect_json",
            file=rel,
            line=exc.lineno,
            column=exc.colno,
            message=f"Malformed Effect JSON: {exc.msg}",
        ))
        return diags
    except ValueError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="malformed_effect_json",
            file=rel,
            line=1,
            message=f"Invalid Effect JSON: {exc}",
        ))
        return diags

    if not isinstance(obj, dict):
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_effect_schema",
            file=rel,
            line=1,
            message="Schema-2 VFX effect root must be a JSON object",
        ))
        return diags

    if obj.get("schema") != 2:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_effect_schema_version",
            file=rel,
            line=_find_json_key_line(raw_text, "schema") or 1,
            message=f"Expected Schema-2 VFX effect ('schema': 2), got {obj.get('schema')!r}",
        ))
    guid = obj.get("assetGuid")
    if not isinstance(guid, str) or not _HEX16_LOWER_RE.fullmatch(guid):
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_effect_guid",
            file=rel,
            line=_find_json_key_line(raw_text, "assetGuid") or 1,
            message=f"Effect 'assetGuid' must be 16 lowercase hex chars, got {guid!r}",
        ))
    clock = obj.get("clock")
    if clock not in _VFX_SCHEMA2_CLOCKS:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_effect_clock",
            file=rel,
            line=_find_json_key_line(raw_text, "clock") or 1,
            message=f"Effect 'clock' must be one of {sorted(_VFX_SCHEMA2_CLOCKS)}, got {clock!r}",
        ))
    step_hz = obj.get("stepHz")
    if type(step_hz) is not int or not 1 <= step_hz <= 1000:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_effect_step_hz",
            file=rel,
            line=_find_json_key_line(raw_text, "stepHz") or 1,
            message=f"Effect 'stepHz' must be an integer in 1..1000, got {step_hz!r}",
        ))
    mode = obj.get("mode")
    if mode not in _VFX_SCHEMA2_MODES:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_effect_mode",
            file=rel,
            line=_find_json_key_line(raw_text, "mode") or 1,
            message=f"Effect 'mode' must be one of {sorted(_VFX_SCHEMA2_MODES)}, got {mode!r}",
        ))
    recovery = obj.get("recovery")
    if recovery not in _VFX_SCHEMA2_RECOVERIES:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_effect_recovery",
            file=rel,
            line=_find_json_key_line(raw_text, "recovery") or 1,
            message=f"Effect 'recovery' must be one of {sorted(_VFX_SCHEMA2_RECOVERIES)}, got {recovery!r}",
        ))

    emitters = obj.get("emitters")
    if not isinstance(emitters, list) or not emitters:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_effect_emitters",
            file=rel,
            line=_find_json_key_line(raw_text, "emitters") or 1,
            message="Schema-2 VFX effect must contain a non-empty 'emitters' array",
        ))
        return diags

    seen_ids: set[int] = set()
    on_death_refs: list[tuple[int, int]] = []
    parent_of: dict[int, int] = {}
    for idx, em in enumerate(emitters):
        if not isinstance(em, dict):
            diags.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code="invalid_effect_emitter",
                file=rel,
                line=_find_json_key_line(raw_text, "emitters") or 1,
                message=f"emitters[{idx}] must be a JSON object",
            ))
            continue
        eid = em.get("emitterId")
        if type(eid) is not int or eid <= 0 or eid in seen_ids:
            diags.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code="invalid_emitter_id",
                file=rel,
                line=_find_json_key_line(raw_text, "emitterId") or 1,
                message=f"emitters[{idx}].emitterId must be a unique positive integer, got {eid!r}",
            ))
        else:
            seen_ids.add(eid)
        space = em.get("space")
        if space not in _VFX_SCHEMA2_SPACES:
            diags.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code="invalid_emitter_space",
                file=rel,
                line=_find_json_key_line(raw_text, "space") or 1,
                message=f"emitters[{idx}].space must be 'local' or 'world', got {space!r}",
            ))
        max_p = em.get("maxParticles")
        if type(max_p) is not int or max_p < 1 or max_p > 65536:
            diags.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code="invalid_emitter_max_particles",
                file=rel,
                line=_find_json_key_line(raw_text, "maxParticles") or 1,
                message=f"emitters[{idx}].maxParticles must be an integer in 1..65536, got {max_p!r}",
            ))
        lt = em.get("lifetime")
        if not (_is_number(lt) and float(lt) > 0.0):
            diags.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code="invalid_emitter_lifetime",
                file=rel,
                line=_find_json_key_line(raw_text, "lifetime") or 1,
                message=f"emitters[{idx}].lifetime must be a positive number, got {lt!r}",
            ))
        if "size" in em:
            sz = em["size"]
            if not (isinstance(sz, list) and len(sz) == 2 and all(_is_number(v) and float(v) > 0.0 for v in sz)):
                diags.append(_make_diagnostic(
                    severity="error",
                    category="vfx",
                    code="invalid_emitter_size",
                    file=rel,
                    line=_find_json_key_line(raw_text, "size") or 1,
                    message=f"emitters[{idx}].size must be a 2-element positive number array [w, h], got {sz!r}",
                ))
        if "onDeath" in em:
            od = em["onDeath"]
            if not isinstance(od, dict) or type(od.get("source")) is not int:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="vfx",
                    code="invalid_emitter_on_death",
                    file=rel,
                    line=_find_json_key_line(raw_text, "onDeath") or 1,
                    message=f"emitters[{idx}].onDeath must specify an integer 'source' emitterId",
                ))
            else:
                src_id = od["source"]
                on_death_refs.append((idx, src_id))
                if type(eid) is int and eid > 0:
                    parent_of[eid] = src_id
        outputs = em.get("outputs")
        if not isinstance(outputs, list) or not outputs:
            diags.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code="invalid_emitter_outputs",
                file=rel,
                line=_find_json_key_line(raw_text, "outputs") or 1,
                message=f"emitters[{idx}].outputs must be a non-empty array",
            ))
            continue
        for oidx, out_item in enumerate(outputs):
            if not isinstance(out_item, dict):
                diags.append(_make_diagnostic(
                    severity="error",
                    category="vfx",
                    code="invalid_emitter_output",
                    file=rel,
                    line=_find_json_key_line(raw_text, "outputs") or 1,
                    message=f"emitters[{idx}].outputs[{oidx}] must be an object",
                ))
                continue
            okind = out_item.get("kind")
            if okind not in _VFX_SCHEMA2_OUTPUT_KINDS:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="vfx",
                    code="invalid_output_kind",
                    file=rel,
                    line=_find_json_key_line(raw_text, "kind") or 1,
                    message=f"emitters[{idx}].outputs[{oidx}].kind must be one of {sorted(_VFX_SCHEMA2_OUTPUT_KINDS)}, got {okind!r}",
                ))
            for guid_field in ("material", "texture"):
                gval = out_item.get(guid_field)
                if not isinstance(gval, str) or not _HEX16_LOWER_RE.fullmatch(gval):
                    diags.append(_make_diagnostic(
                        severity="error",
                        category="vfx",
                        code=f"invalid_output_{guid_field}_guid",
                        file=rel,
                        line=_find_json_key_line(raw_text, guid_field) or 1,
                        message=f"emitters[{idx}].outputs[{oidx}].{guid_field} must be a 16-char lowercase hex GUID, got {gval!r}",
                    ))

    for idx, src_id in on_death_refs:
        if src_id not in seen_ids:
            diags.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code="dangling_on_death_source",
                file=rel,
                line=_find_json_key_line(raw_text, "onDeath") or 1,
                message=f"emitters[{idx}].onDeath.source={src_id} does not match any emitterId in this effect",
            ))

    # Multi-node dependency graph checks: self-reference, cycles, and max cascade depth <= 2.
    reported_cycles: set[tuple[int, ...]] = set()
    for eid in sorted(parent_of):
        src_id = parent_of[eid]
        if src_id == eid:
            diags.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code="self_reference",
                file=rel,
                line=_find_json_key_line(raw_text, "onDeath") or 1,
                message=f"emitterId {eid} cannot reference itself in onDeath.source",
            ))
            continue
        if src_id not in seen_ids:
            continue
        chain: list[int] = [eid]
        seen_pos: dict[int, int] = {eid: 0}
        cur_id = eid
        while cur_id in parent_of:
            nxt = parent_of[cur_id]
            if nxt == cur_id or nxt not in seen_ids:
                break
            if nxt in seen_pos:
                cycle_slice = chain[seen_pos[nxt]:] + [nxt]
                ring = cycle_slice[:-1]
                min_i = ring.index(min(ring))
                canon = tuple(ring[min_i:] + ring[:min_i])
                if canon not in reported_cycles:
                    reported_cycles.add(canon)
                    diags.append(_make_diagnostic(
                        severity="error",
                        category="vfx",
                        code="dependency_cycle",
                        file=rel,
                        line=_find_json_key_line(raw_text, "onDeath") or 1,
                        message=f"onDeath dependency cycle detected: {' -> '.join(str(x) for x in cycle_slice)}",
                    ))
                break
            seen_pos[nxt] = len(chain)
            chain.append(nxt)
            cur_id = nxt
        else:
            depth = len(chain) - 1
            if depth > 2:
                diags.append(_make_diagnostic(
                    severity="error",
                    category="vfx",
                    code="cascade_depth_exceeded",
                    file=rel,
                    line=_find_json_key_line(raw_text, "onDeath") or 1,
                    message=f"emitterId {eid} cascade depth {depth} exceeds NEF1 limit 2",
                ))
    return diags


def _check_vfx_schema1_emitter(
    rel: str,
    raw_bytes: bytes,
    atlas: dict[str, Any] | None,
    effect_compiler: Path | None,
    env: dict[str, str],
) -> list[dict[str, Any]]:
    """Validate a Schema-1 single emitter JSON with file/line diagnostics (+ optional P12 tool)."""
    diags: list[dict[str, Any]] = []
    if len(raw_bytes) > 256 * 1024:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="vfx_emitter_too_large",
            file=rel,
            line=1,
            message=f"vfxJson '{rel}' exceeds the 256 KiB emitter limit ({len(raw_bytes)} bytes)",
        ))
        return diags
    try:
        raw_text = raw_bytes.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_vfx_utf8",
            file=rel,
            line=1,
            message=f"vfxJson '{rel}' is not valid UTF-8: {exc}",
        ))
        return diags
    try:
        obj = json.loads(raw_text, parse_constant=_reject_json_constant)
    except json.JSONDecodeError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="malformed_vfx_json",
            file=rel,
            line=exc.lineno,
            column=exc.colno,
            message=f"Malformed vfxJson: {exc.msg}",
        ))
        return diags
    except ValueError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="malformed_vfx_json",
            file=rel,
            line=1,
            message=f"Invalid vfxJson: {exc}",
        ))
        return diags

    if not isinstance(obj, dict) or not obj:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_vfx_emitter",
            file=rel,
            line=1,
            message="vfxJson must be a non-empty JSON object",
        ))
        return diags
    if obj.get("schema") == 2:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="schema2_in_vfx_json",
            file=rel,
            line=_find_json_key_line(raw_text, "schema") or 1,
            message="vfxJson expects a Schema-1 single emitter; register Schema-2 effects via presentationCatalog or *.effect.json",
        ))
        return diags

    try:
        _validate_emitter_textures(rel, obj, atlas)
    except PipelineError as exc:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_emitter_texture_key",
            file=rel,
            line=_find_json_key_line(raw_text, "textureKey") or 1,
            message=exc.message,
        ))

    if "outputs" in obj and "materialKey" in obj:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="conflicting_emitter_outputs",
            file=rel,
            line=_find_json_key_line(raw_text, "materialKey") or 1,
            message="Specify either 'outputs[]' or top-level 'materialKey', not both",
        ))
    lt_min = obj.get("lifetimeMin")
    lt_max = obj.get("lifetimeMax")
    if lt_min is None or lt_max is None:
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="missing_emitter_lifetime",
            file=rel,
            line=_find_json_key_line(raw_text, "lifetimeMin") or _find_json_key_line(raw_text, "lifetimeMax") or 1,
            message="Schema-1 vfxJson requires both 'lifetimeMin' and 'lifetimeMax'",
        ))
    elif not (_is_number(lt_min) and _is_number(lt_max) and float(lt_min) > 0.0 and float(lt_max) >= float(lt_min)):
        diags.append(_make_diagnostic(
            severity="error",
            category="vfx",
            code="invalid_emitter_lifetime",
            file=rel,
            line=_find_json_key_line(raw_text, "lifetimeMin") or 1,
            message=f"Expected 0 < lifetimeMin <= lifetimeMax, got ({lt_min!r}, {lt_max!r})",
        ))
    for sz_key in ("initialSizeMin", "initialSizeMax"):
        if sz_key in obj:
            val = obj[sz_key]
            if not (isinstance(val, list) and len(val) == 2 and all(_is_number(v) and float(v) > 0.0 for v in val)):
                diags.append(_make_diagnostic(
                    severity="error",
                    category="vfx",
                    code="invalid_emitter_size",
                    file=rel,
                    line=_find_json_key_line(raw_text, sz_key) or 1,
                    message=f"{sz_key} must be a 2-element positive array [w, h], got {val!r}",
                ))
    if "maxParticles" in obj:
        mp = obj["maxParticles"]
        if type(mp) is not int or mp < 1:
            diags.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code="invalid_emitter_max_particles",
                file=rel,
                line=_find_json_key_line(raw_text, "maxParticles") or 1,
                message=f"maxParticles must be a positive integer, got {mp!r}",
            ))

    # Optional deep validation with host nova_vfx_cook_cli if configured.
    if not diags and (effect_compiler is not None or env.get("NOVA_VFX_COOK_CLI", "").strip()):
        try:
            _validate_vfx_emitter(rel, raw_bytes, effect_compiler, env)
        except PipelineError as exc:
            diags.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code=exc.code,
                file=rel,
                line=1,
                message=exc.message,
            ))
    return diags


def run_project_check(
    project_dir: Path,
    *,
    runner: Path | None = None,
    effect_compiler: Path | None = None,
    env: dict[str, str] | None = None,
) -> dict[str, Any]:
    """One-command fast preflight: manifest, asset path safety, script syntax/entry, locale graph, and VFX preflight."""
    active_env = dict(os.environ if env is None else env)
    diagnostics: list[dict[str, Any]] = []
    root_raw = Path(project_dir)

    def _summarize(resolved_str: str) -> dict[str, Any]:
        per_cat: dict[str, dict[str, Any]] = {}
        for cat in _CHECK_CATEGORIES:
            cat_diags = [d for d in diagnostics if d["category"] == cat]
            errs = sum(1 for d in cat_diags if d["severity"] == "error")
            warns = sum(1 for d in cat_diags if d["severity"] == "warning")
            per_cat[cat] = {"ok": errs == 0, "errors": errs, "warnings": warns}
        total_err = sum(1 for d in diagnostics if d["severity"] == "error")
        total_warn = sum(1 for d in diagnostics if d["severity"] == "warning")
        return {
            "schemaVersion": 1,
            "ok": total_err == 0,
            "project": resolved_str,
            "checks": per_cat,
            "errorCount": total_err,
            "warningCount": total_warn,
            "diagnostics": diagnostics,
        }

    if not root_raw.exists() or not root_raw.is_dir():
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="missing_project_dir",
            file="nova.project.json",
            line=1,
            message=f"Project directory does not exist or is not a directory: {root_raw}",
        ))
        return _summarize(str(root_raw))

    root = root_raw.resolve()
    cfg_path = root / "nova.project.json"
    if cfg_path.is_symlink():
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="paths",
            code="symlink_rejected",
            file="nova.project.json",
            line=1,
            message="nova.project.json must not be a symlink",
        ))
        return _summarize(str(root))
    if not cfg_path.is_file():
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="missing_project_config",
            file="nova.project.json",
            line=1,
            message=f"Missing nova.project.json in {root}",
            hint="Run 'nova_build.py init <out-dir> --name <game_id>' to scaffold a valid project.",
        ))
        return _summarize(str(root))

    try:
        raw_cfg_text = cfg_path.read_text(encoding="utf-8")
    except (OSError, UnicodeDecodeError) as exc:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="invalid_project_config",
            file="nova.project.json",
            line=1,
            message=f"Cannot read nova.project.json as UTF-8: {exc}",
        ))
        return _summarize(str(root))

    try:
        project_cfg = json.loads(
            raw_cfg_text,
            parse_constant=_reject_json_constant,
            object_pairs_hook=_reject_duplicate_json_keys,
        )
    except json.JSONDecodeError as exc:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="malformed_project_json",
            file="nova.project.json",
            line=exc.lineno,
            column=exc.colno,
            message=f"Malformed JSON in nova.project.json: {exc.msg}",
        ))
        return _summarize(str(root))
    except ValueError as exc:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="invalid_project_config",
            file="nova.project.json",
            line=1,
            message=f"Invalid nova.project.json: {exc}",
        ))
        return _summarize(str(root))

    if not isinstance(project_cfg, dict):
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="invalid_project_config",
            file="nova.project.json",
            line=1,
            message="nova.project.json root must be a JSON object",
        ))
        return _summarize(str(root))

    # ---- 1. Manifest Schema & Config Checks ----
    try:
        _check_retired_animation_fields(project_cfg)
    except PipelineError as exc:
        field = str(exc.details.get("field", "animJson")).split(".")[-1]
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code=exc.code,
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, field),
            message=exc.message,
            hint=exc.details.get("migration"),
        ))

    proj_name = project_cfg.get("projectName")
    if not isinstance(proj_name, str) or not proj_name:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="missing_project_name",
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, "projectName") or 1,
            message="'projectName' must be a non-empty identifier string",
        ))
    else:
        try:
            validate_identifier(proj_name, label="projectName")
        except PathTraversalError as exc:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="manifest",
                code="invalid_project_name",
                file="nova.project.json",
                line=_find_json_key_line(raw_cfg_text, "projectName"),
                message=str(exc),
            ))

    game_id = project_cfg.get("gameId")
    if not isinstance(game_id, str) or not game_id:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="missing_game_id",
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, "gameId") or 1,
            message="'gameId' must be a non-empty identifier string",
        ))
    else:
        try:
            validate_identifier(game_id, label="gameId")
            if game_id.endswith(".") or len(game_id.encode("utf-8")) > 63:
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="manifest",
                    code="invalid_game_id",
                    file="nova.project.json",
                    line=_find_json_key_line(raw_cfg_text, "gameId"),
                    message=f"Invalid gameId '{game_id}': trailing dot or >63 bytes rejected",
                ))
            elif not re.fullmatch(r"[A-Za-z0-9_-]{1,47}", game_id):
                diagnostics.append(_make_diagnostic(
                    severity="warning",
                    category="manifest",
                    code="game_id_native_compat",
                    file="nova.project.json",
                    line=_find_json_key_line(raw_cfg_text, "gameId"),
                    message=f"gameId '{game_id}' will be rejected by --compile-native / native exports (must match [A-Za-z0-9_-]{{1,47}})",
                    hint="Use only ASCII letters, digits, '_' and '-' (1..47 chars) for compiled Web & native builds.",
                ))
        except PathTraversalError as exc:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="manifest",
                code="invalid_game_id",
                file="nova.project.json",
                line=_find_json_key_line(raw_cfg_text, "gameId"),
                message=str(exc),
            ))

    try:
        _check_runtime_mode(project_cfg.get("runtimeMode"), "web")
    except PipelineError as exc:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code=exc.code,
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, "runtimeMode"),
            message=exc.message,
        ))

    try:
        _resolve_web_simulation_mode(project_cfg)
    except PipelineError as exc:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code=exc.code,
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, "simulationMode") or 1,
            message=exc.message,
            hint=exc.details.get("migration"),
        ))

    # Optional runtime.workerThreads and ui.defaultTheme validation (checked independently for full diagnostics).
    try:
        validate_runtime_config(project_cfg.get("runtime"))
    except ResolveError as exc:
        field_key = str(exc.details.get("field", "runtime")).split(".")[-1]
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code=exc.code,
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, field_key) or 1,
            message=exc.message,
        ))
    try:
        validate_ui_config(project_cfg.get("ui"))
    except ResolveError as exc:
        field_key = str(exc.details.get("field", "ui")).split(".")[-1]
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code=exc.code,
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, field_key) or 1,
            message=exc.message,
        ))

    r2d_raw = project_cfg.get("runtime2d", {})
    if not isinstance(r2d_raw, dict):
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="invalid_runtime2d",
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, "runtime2d"),
            message="'runtime2d' must be a JSON object",
        ))
        r2d_raw = {}
    else:
        for num_field, lo, hi in (("initialLevelId", 1, 1000000), ("width", 64, 4096), ("height", 64, 4096)):
            if num_field in r2d_raw:
                val = r2d_raw[num_field]
                if type(val) is not int or not lo <= val <= hi:
                    diagnostics.append(_make_diagnostic(
                        severity="error",
                        category="manifest",
                        code="invalid_runtime2d_field",
                        file="nova.project.json",
                        line=_find_json_key_line(raw_cfg_text, num_field),
                        message=f"runtime2d.{num_field} must be an integer in {lo}..{hi}, got {val!r}",
                    ))
        if "initialSceneName" in r2d_raw:
            scene = r2d_raw["initialSceneName"]
            if not isinstance(scene, str) or not scene.strip() or len(scene) > 47:
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="manifest",
                    code="invalid_runtime2d_field",
                    file="nova.project.json",
                    line=_find_json_key_line(raw_cfg_text, "initialSceneName"),
                    message="runtime2d.initialSceneName must be a non-empty string of 1..47 chars",
                ))

    try:
        _validate_subpackage_closure(project_cfg)
    except PipelineError as exc:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code=exc.code,
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, "subpackages") or 1,
            message=exc.message,
        ))

    if "target" in project_cfg or "profile" in project_cfg:
        chk_target = str(project_cfg.get("target", "web"))
        chk_profile = str(project_cfg.get("profile", "release-2d-web-source"))
        chk_backend = project_cfg.get("backend") or project_cfg.get("backendType") or project_cfg.get("gpuBackend")
        try:
            resolve_feature_profile(chk_target, chk_profile, project_cfg, backend=chk_backend)
        except ResolveError as exc:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="manifest",
                code=exc.code,
                file="nova.project.json",
                line=_find_json_key_line(raw_cfg_text, "profile") or _find_json_key_line(raw_cfg_text, "target") or 1,
                message=exc.message,
            ))

    # ---- 2. Asset Path Safety & Required Files Checks ----
    validated_deps: dict[str, Path] = {}
    raw_req_deps = project_cfg.get("requiredProjectFiles")
    if not isinstance(raw_req_deps, list) or not raw_req_deps:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="paths",
            code="missing_required_project_files",
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, "requiredProjectFiles") or 1,
            message="'requiredProjectFiles' must be a non-empty array of relative POSIX asset paths",
        ))
        raw_req_deps = []

    seen_deps: set[str] = set()
    for dep in raw_req_deps:
        if not isinstance(dep, str) or not dep.strip():
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="paths",
                code="invalid_asset_path",
                file="nova.project.json",
                line=_find_json_key_line(raw_cfg_text, "requiredProjectFiles"),
                message=f"requiredProjectFiles entry must be a non-empty string, got {dep!r}",
            ))
            continue
        dep_line = _find_json_string_line(raw_cfg_text, dep)
        if "\\" in dep:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="paths",
                code="non_posix_asset_path",
                file="nova.project.json",
                line=dep_line,
                message=f"Asset path '{dep}' must use forward slashes ('/')",
            ))
        if dep in seen_deps:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="paths",
                code="duplicate_required_file",
                file="nova.project.json",
                line=dep_line,
                message=f"Duplicate requiredProjectFiles entry '{dep}'",
            ))
            continue
        seen_deps.add(dep)
        try:
            disk_path = safe_join(root, dep, label="requiredProjectFiles entry")
        except PathTraversalError as exc:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="paths",
                code="path_traversal_rejected",
                file="nova.project.json",
                line=dep_line,
                message=str(exc),
                hint="All project assets must use safe relative paths inside the project root.",
            ))
            continue
        unres = root.joinpath(*dep.split("/"))
        if unres.is_symlink() or disk_path.is_symlink():
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="paths",
                code="symlink_asset_rejected",
                file="nova.project.json",
                line=dep_line,
                message=f"Asset '{dep}' must not be a symlink",
            ))
            continue
        if not disk_path.is_file():
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="paths",
                code="missing_project_file",
                file="nova.project.json",
                line=dep_line,
                message=f"Declared asset '{dep}' does not exist on disk",
            ))
            continue
        validated_deps[dep] = disk_path

    # Validate additional path references outside requiredProjectFiles for traversal safety.
    extra_path_refs: list[tuple[str, Any]] = [
        ("entryScript", project_cfg.get("entryScript")),
        ("runtime2d.entryScript", r2d_raw.get("entryScript")),
        ("uiRml", project_cfg.get("uiRml")),
        ("uiRcss", project_cfg.get("uiRcss")),
        ("spritePng", project_cfg.get("spritePng")),
        ("vfxJson", project_cfg.get("vfxJson")),
        ("runtime2d.vfxJson", r2d_raw.get("vfxJson")),
        ("runtime2d.atlasManifestJson", r2d_raw.get("atlasManifestJson")),
        ("runtime2d.localeFallbackGraphJson", r2d_raw.get("localeFallbackGraphJson")),
        ("runtime2d.actionMapJson", r2d_raw.get("actionMapJson")),
    ]
    for field_label, val in extra_path_refs:
        if val is None:
            continue
        if not isinstance(val, str) or not val.strip():
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="paths",
                code="invalid_asset_path",
                file="nova.project.json",
                line=_find_json_key_line(raw_cfg_text, field_label.split(".")[-1]),
                message=f"Field '{field_label}' must be a non-empty relative path string",
            ))
            continue
        if val not in seen_deps:
            try:
                safe_join(root, val, label=field_label)
            except PathTraversalError as exc:
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="paths",
                    code="path_traversal_rejected",
                    file="nova.project.json",
                    line=_find_json_string_line(raw_cfg_text, val) or _find_json_key_line(raw_cfg_text, field_label.split(".")[-1]),
                    message=str(exc),
                ))

    # Validate PNGs and optional atlas manifest in requiredProjectFiles.
    png_sizes: dict[str, tuple[int, int]] = {}
    for dep_name, dep_path in sorted(validated_deps.items()):
        if dep_name.lower().endswith(".png"):
            try:
                png_sizes[dep_name] = _validate_png_bytes(dep_path.read_bytes(), dep_name)
            except PipelineError as exc:
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="paths",
                    code="invalid_png_asset",
                    file=dep_name,
                    line=1,
                    message=exc.message,
                ))

    atlas_obj: dict[str, Any] | None = None
    atlas_rel = r2d_raw.get("atlasManifestJson")
    if atlas_rel is not None:
        if not isinstance(atlas_rel, str) or atlas_rel not in validated_deps:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="paths",
                code="missing_atlas_manifest",
                file="nova.project.json",
                line=_find_json_key_line(raw_cfg_text, "atlasManifestJson"),
                message=f"runtime2d.atlasManifestJson '{atlas_rel}' must be listed in requiredProjectFiles",
            ))
        else:
            atlas_text = ""
            try:
                atlas_text = validated_deps[atlas_rel].read_text(encoding="utf-8-sig")
                atlas_obj = json.loads(
                    atlas_text,
                    parse_constant=_reject_json_constant,
                    object_pairs_hook=_reject_duplicate_json_keys,
                )
                _validate_atlas_manifest(atlas_rel, atlas_obj, png_sizes)
            except UnicodeDecodeError as exc:
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="paths",
                    code="invalid_atlas_manifest",
                    file=atlas_rel,
                    line=1,
                    message=f"Atlas manifest '{atlas_rel}' is not valid UTF-8: {exc}",
                ))
                atlas_obj = None
            except json.JSONDecodeError as exc:
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="paths",
                    code="malformed_atlas_json",
                    file=atlas_rel,
                    line=exc.lineno,
                    column=exc.colno,
                    message=f"Malformed atlas manifest JSON: {exc.msg}",
                ))
                atlas_obj = None
            except (ValueError, PipelineError) as exc:
                err_msg = exc.message if isinstance(exc, PipelineError) else str(exc)
                err_line = 1
                if atlas_text:
                    for key_hint in ("nineSlice", "flipbook", "tiles", "textures"):
                        if key_hint in err_msg:
                            err_line = _find_json_key_line(atlas_text, key_hint) or 1
                            break
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="paths",
                    code="invalid_atlas_manifest",
                    file=atlas_rel,
                    line=err_line,
                    message=err_msg,
                ))
                atlas_obj = None

    # Validate optional runtime2d.actionMapJson (schema-1 contexts + Wave 9/10 profiles/analogCalibration/combos).
    if "actionMapSha256" in r2d_raw or "actionMapJson" in project_cfg:
        bad_key = "actionMapSha256" if "actionMapSha256" in r2d_raw else "actionMapJson"
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="paths",
            code="invalid_action_map_config",
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, bad_key) or 1,
            message="Use runtime2d.actionMapJson. Its digest is generated by the builder",
        ))
    if "actionMapJson" in r2d_raw:
        action_map_rel = r2d_raw.get("actionMapJson")
        if not _web_project_path(action_map_rel, ".json") or action_map_rel not in validated_deps:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="paths",
                code="missing_action_map",
                file="nova.project.json",
                line=_find_json_key_line(raw_cfg_text, "actionMapJson") or 1,
                message=f"runtime2d.actionMapJson '{action_map_rel}' must reference a JSON file listed in requiredProjectFiles",
            ))
        else:
            action_map_text = ""
            try:
                action_map_text = validated_deps[action_map_rel].read_text(encoding="utf-8-sig")
                action_map_obj = json.loads(
                    action_map_text,
                    parse_constant=_reject_json_constant,
                    object_pairs_hook=_reject_duplicate_json_keys,
                )
                compile_project_map(action_map_obj, "cfg")
            except UnicodeDecodeError as exc:
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="paths",
                    code="invalid_action_map",
                    file=action_map_rel,
                    line=1,
                    message=f"Action map '{action_map_rel}' is not valid UTF-8: {exc}",
                ))
            except json.JSONDecodeError as exc:
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="paths",
                    code="malformed_action_map_json",
                    file=action_map_rel,
                    line=exc.lineno,
                    column=exc.colno,
                    message=f"Malformed action map JSON: {exc.msg}",
                ))
            except (ValueError, RecursionError) as exc:
                err_msg = str(exc)
                err_line = 1
                if action_map_text:
                    for key_hint in (
                        "innerDeadzone", "outerThreshold", "outerDeadzone", "outerSaturation",
                        "axialDeadzone", "responseGamma", "axialSnap", "clampToUnitCircle",
                        "maxStepGapMs", "maxTotalWindowMs", "consumeOnTrigger", "requiredModifiers",
                        "gamepadSticks", "gamepadButtons", "gamepadAxes",
                        "combos", "profiles", "analogCalibration", "contexts", "schemaVersion",
                    ):
                        if key_hint in err_msg:
                            err_line = _find_json_key_line(action_map_text, key_hint) or 1
                            break
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="paths",
                    code="invalid_action_map",
                    file=action_map_rel,
                    line=err_line,
                    message=err_msg,
                ))

    # Validate UI RML and RCSS presence & basic structure.
    rml_rel = project_cfg.get("uiRml") or next((n for n in sorted(validated_deps) if n.lower().endswith(".rml")), None)
    if not rml_rel or rml_rel not in validated_deps:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="missing_ui_rml",
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, "uiRml") or 1,
            message="Project requires a non-empty .rml UI layout listed in requiredProjectFiles (uiRml)",
        ))
    else:
        try:
            rml_text = validated_deps[rml_rel].read_text(encoding="utf-8-sig")
            if not rml_text.strip() or "<rml" not in rml_text.lower() or "<body" not in rml_text.lower():
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="manifest",
                    code="invalid_ui_rml",
                    file=rml_rel,
                    line=1,
                    message=f"UI RML layout '{rml_rel}' must contain valid <rml> and <body> elements",
                ))
        except UnicodeDecodeError as exc:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="manifest",
                code="invalid_ui_rml",
                file=rml_rel,
                line=1,
                message=f"UI RML layout '{rml_rel}' is not valid UTF-8: {exc}",
            ))

    rcss_rel = project_cfg.get("uiRcss") or next((n for n in sorted(validated_deps) if n.lower().endswith(".rcss")), None)
    if not rcss_rel or rcss_rel not in validated_deps:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="manifest",
            code="missing_ui_rcss",
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, "uiRcss") or 1,
            message="Project requires a non-empty .rcss stylesheet listed in requiredProjectFiles (uiRcss)",
        ))
    else:
        try:
            rcss_text = validated_deps[rcss_rel].read_text(encoding="utf-8-sig")
            if not rcss_text.strip():
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="manifest",
                    code="invalid_ui_rcss",
                    file=rcss_rel,
                    line=1,
                    message=f"UI RCSS stylesheet '{rcss_rel}' must not be empty",
                ))
        except UnicodeDecodeError as exc:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="manifest",
                code="invalid_ui_rcss",
                file=rcss_rel,
                line=1,
                message=f"UI RCSS stylesheet '{rcss_rel}' is not valid UTF-8: {exc}",
            ))

    # Validate optional multi-theme token file (ui.themesJson or ui/themes.json).
    ui_cfg_obj = project_cfg.get("ui")
    configured_theme = (
        ui_cfg_obj.get("defaultTheme")
        if isinstance(ui_cfg_obj, dict) and isinstance(ui_cfg_obj.get("defaultTheme"), str)
        else None
    )
    themes_rel: str | None = None
    if isinstance(ui_cfg_obj, dict) and "themesJson" in ui_cfg_obj and ui_cfg_obj["themesJson"] is not None:
        raw_t = ui_cfg_obj["themesJson"]
        if not isinstance(raw_t, str) or raw_t not in validated_deps:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="manifest",
                code="missing_ui_themes",
                file="nova.project.json",
                line=_find_json_key_line(raw_cfg_text, "themesJson") or 1,
                message=f"ui.themesJson '{raw_t}' must be listed in requiredProjectFiles and exist on disk",
            ))
        else:
            themes_rel = raw_t
    elif "ui/themes.json" in validated_deps:
        themes_rel = "ui/themes.json"
    if themes_rel is not None:
        diagnostics.extend(_check_ui_themes_json(
            themes_rel,
            validated_deps[themes_rel].read_bytes(),
            configured_default_theme=configured_theme,
        ))

    # ---- 3. Script Syntax & Entry Check ----
    try:
        entry_rel = _resolve_runtime2d_entry(project_cfg, validated_deps, stage="01_validate_config")
    except PipelineError as exc:
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="script",
            code=exc.code,
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, "entryScript") or 1,
            message=exc.message,
        ))
        entry_rel = None

    if entry_rel is not None:
        script_bytes = validated_deps[entry_rel].read_bytes()
        if len(script_bytes) > 1024 * 1024:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="script",
                code="script_too_large",
                file=entry_rel,
                line=1,
                message=f"Entry script '{entry_rel}' exceeds 1 MiB ({len(script_bytes)} bytes)",
            ))
        else:
            try:
                script_text = script_bytes.decode("utf-8").removeprefix("\ufeff")
            except UnicodeDecodeError as exc:
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="script",
                    code="invalid_script_utf8",
                    file=entry_rel,
                    line=1,
                    message=f"Invalid UTF-8 in '{entry_rel}' at byte {exc.start}: {exc.reason}",
                ))
            else:
                if not script_text.strip() or "\x00" in script_text:
                    diagnostics.append(_make_diagnostic(
                        severity="error",
                        category="script",
                        code="invalid_script_source",
                        file=entry_rel,
                        line=1,
                        message=f"Entry script '{entry_rel}' is empty or contains NUL bytes",
                    ))
                else:
                    diagnostics.extend(_check_dascript_syntax_and_entry(entry_rel, script_text))
                    if runner is not None:
                        from .check_script import check_project_script

                        runner_res = check_project_script(root, runner)
                        if not runner_res["ok"]:
                            diagnostics.append(_make_diagnostic(
                                severity="error",
                                category="script",
                                code=str(runner_res.get("code", "script_compile_failed")),
                                file=entry_rel,
                                line=runner_res.get("line") or 1,
                                column=runner_res.get("column"),
                                message=str(runner_res.get("message", "Script runner failed")),
                            ))

    # ---- 4. Locale Tables & Fallback Graph Check ----
    loc_cfg = project_cfg.get("locales", {})
    if not isinstance(loc_cfg, dict):
        diagnostics.append(_make_diagnostic(
            severity="error",
            category="locales",
            code="invalid_locales_config",
            file="nova.project.json",
            line=_find_json_key_line(raw_cfg_text, "locales") or 1,
            message="'locales' must be a JSON object mapping BCP-47 tags to CSV paths",
        ))
        locale_files: dict[str, str] = {}
    else:
        locale_files = dict(loc_cfg)
        for tag in FIXED_LOCALES.values():
            if tag not in locale_files:
                matches = [p for p in validated_deps if p.rsplit("/", 1)[-1].lower() == tag.lower() + ".csv"]
                if len(matches) > 1:
                    diagnostics.append(_make_diagnostic(
                        severity="error",
                        category="locales",
                        code="ambiguous_locale_file",
                        file="nova.project.json",
                        line=_find_json_key_line(raw_cfg_text, "locales") or 1,
                        message=f"Duplicate locale CSV candidates for {tag!r}: {matches}",
                    ))
                elif matches:
                    locale_files[tag] = matches[0]

    locale_key_sets: dict[str, tuple[str, set[str]]] = {}
    locale_parsed_tables: dict[str, tuple[str, dict[str, dict[str, Any]]]] = {}
    for tag, loc_rel in sorted(locale_files.items()):
        if not isinstance(loc_rel, str) or loc_rel not in validated_deps:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="locales",
                code="missing_locale_file",
                file="nova.project.json",
                line=_find_json_string_line(raw_cfg_text, str(loc_rel)) or _find_json_key_line(raw_cfg_text, "locales") or 1,
                message=f"Locale '{tag}' file '{loc_rel}' must be listed in requiredProjectFiles and exist on disk",
            ))
            continue
        loc_payload = validated_deps[loc_rel].read_bytes()
        csv_diags, key_set = _check_locale_csv_diagnostics(loc_rel, loc_payload)
        diagnostics.extend(csv_diags)
        locale_key_sets[tag] = (loc_rel, key_set)
        if not any(d["severity"] == "error" for d in csv_diags):
            try:
                locale_parsed_tables[tag] = (loc_rel, parse_locale_csv(loc_payload))
            except ValueError:
                pass

    locale_graph_obj: Any = None
    graph_rel = r2d_raw.get("localeFallbackGraphJson")
    graph_ok = True
    if "localeFallbackGraphJson" in r2d_raw:
        if not isinstance(graph_rel, str) or graph_rel not in validated_deps:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="locales",
                code="missing_locale_graph",
                file="nova.project.json",
                line=_find_json_key_line(raw_cfg_text, "localeFallbackGraphJson") or 1,
                message=f"runtime2d.localeFallbackGraphJson '{graph_rel}' must be listed in requiredProjectFiles",
            ))
            graph_ok = False
        else:
            try:
                graph_text = validated_deps[graph_rel].read_text(encoding="utf-8-sig")
                locale_graph_obj = json.loads(
                    graph_text,
                    parse_constant=_reject_json_constant,
                    object_pairs_hook=_reject_duplicate_json_keys,
                )
            except json.JSONDecodeError as exc:
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="locales",
                    code="malformed_locale_graph",
                    file=graph_rel,
                    line=exc.lineno,
                    column=exc.colno,
                    message=f"Malformed locale graph JSON: {exc.msg}",
                ))
                graph_ok = False
            except ValueError as exc:
                diagnostics.append(_make_diagnostic(
                    severity="error",
                    category="locales",
                    code="invalid_locale_graph",
                    file=graph_rel,
                    line=1,
                    message=f"Invalid locale graph JSON: {exc}",
                ))
                graph_ok = False
    if graph_ok:
        try:
            resolve_locale_graph(r2d_raw, locale_files, locale_graph_obj)
        except ValueError as exc:
            err_file = graph_rel if isinstance(graph_rel, str) and graph_rel in validated_deps else "nova.project.json"
            err_line = 1
            if err_file == "nova.project.json":
                err_line = _find_json_key_line(raw_cfg_text, "initialLocale") or _find_json_key_line(raw_cfg_text, "locales") or 1
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="locales",
                code="invalid_locale_graph",
                file=err_file,
                line=err_line,
                message=str(exc),
            ))

    # Cross-locale key parity warning (helpful DX without blocking intentional fallback).
    if len(locale_key_sets) > 1:
        all_keys: set[str] = set()
        for _, ks in locale_key_sets.values():
            all_keys.update(ks)
        for tag, (loc_rel, ks) in sorted(locale_key_sets.items()):
            missing_keys = sorted(all_keys - ks)
            if missing_keys:
                sample = ", ".join(missing_keys[:5])
                suffix = f" (+{len(missing_keys) - 5} more)" if len(missing_keys) > 5 else ""
                diagnostics.append(_make_diagnostic(
                    severity="warning",
                    category="locales",
                    code="locale_missing_keys",
                    file=loc_rel,
                    line=1,
                    message=f"Locale '{tag}' is missing {len(missing_keys)} key(s) present in other locales: {sample}{suffix}",
                ))

    # Placeholder parity, empty translations, and .rml/.das key reference audit.
    if locale_parsed_tables:
        audit_base: str | None = None
        if isinstance(locale_graph_obj, dict):
            cand_default = locale_graph_obj.get("defaultLocale")
            if isinstance(cand_default, str) and cand_default in locale_parsed_tables:
                audit_base = cand_default
        if audit_base is None:
            cand_initial = r2d_raw.get("initialLocale")
            if isinstance(cand_initial, str) and cand_initial in locale_parsed_tables:
                audit_base = cand_initial

        source_texts: dict[str, str] = {}
        for dep_rel, dep_path in sorted(validated_deps.items()):
            if dep_rel.lower().endswith((".rml", ".das")) and dep_path.is_file():
                try:
                    source_texts[dep_rel] = dep_path.read_text(encoding="utf-8", errors="replace")
                except OSError:
                    pass

        audit_res = audit_locale_tables(
            {tag: entries for tag, (_, entries) in locale_parsed_tables.items()},
            base_locale=audit_base,
            source_files=source_texts,
        )
        for issue in audit_res["placeholderIssues"]:
            tag = issue["locale"]
            loc_rel = locale_parsed_tables[tag][0]
            diag_code = (
                "locale_malformed_placeholder"
                if issue["kind"] == "malformed_placeholder"
                else "locale_placeholder_mismatch"
            )
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="locales",
                code=diag_code,
                file=loc_rel,
                line=issue.get("line") or 1,
                message=issue["message"],
            ))
        for tag, stats in sorted(audit_res["locales"].items()):
            loc_rel, entries = locale_parsed_tables[tag]
            for empty_key in stats["emptyKeys"]:
                diagnostics.append(_make_diagnostic(
                    severity="warning",
                    category="locales",
                    code="locale_empty_translation",
                    file=loc_rel,
                    line=entries[empty_key].get("line") or 1,
                    message=f"Locale '{tag}' key '{empty_key}' has an empty translation",
                ))
        for ref in audit_res["missingReferencedKeys"]:
            diagnostics.append(_make_diagnostic(
                severity="warning",
                category="locales",
                code="locale_missing_referenced_key",
                file=ref["file"],
                line=ref["line"],
                message=f"Referenced locale key '{ref['key']}' ({ref['kind']}) is not defined in any locale table",
            ))

    # ---- 5. VFX / Emitter Preflight ----
    if "vfxJson" in project_cfg or "vfxJson" in r2d_raw:
        vfx_rel = project_cfg.get("vfxJson", r2d_raw.get("vfxJson"))
        if not isinstance(vfx_rel, str) or vfx_rel not in validated_deps:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code="missing_vfx_json",
                file="nova.project.json",
                line=_find_json_key_line(raw_cfg_text, "vfxJson") or 1,
                message=f"vfxJson '{vfx_rel}' must be listed in requiredProjectFiles",
            ))
        else:
            diagnostics.extend(_check_vfx_schema1_emitter(
                vfx_rel, validated_deps[vfx_rel].read_bytes(), atlas_obj, effect_compiler, active_env,
            ))

    # Discover Schema-2 effect JSONs from presentationCatalog (kind == Effect) and *.effect.json files.
    effect_files: list[str] = []
    seen_effects: set[str] = set()
    pres_cat = project_cfg.get("presentationCatalog")
    if isinstance(pres_cat, dict) and isinstance(pres_cat.get("assets"), list):
        for item in pres_cat["assets"]:
            if isinstance(item, dict) and item.get("kind") == "Effect":
                ep = item.get("path")
                if isinstance(ep, str) and ep not in seen_effects:
                    seen_effects.add(ep)
                    effect_files.append(ep)
    for dep_name in sorted(validated_deps):
        if dep_name.lower().endswith(".effect.json") and dep_name not in seen_effects:
            seen_effects.add(dep_name)
            effect_files.append(dep_name)

    for eff_rel in effect_files:
        if eff_rel not in validated_deps:
            diagnostics.append(_make_diagnostic(
                severity="error",
                category="vfx",
                code="missing_effect_file",
                file="nova.project.json",
                line=_find_json_string_line(raw_cfg_text, eff_rel) or 1,
                message=f"Effect asset '{eff_rel}' must be listed in requiredProjectFiles and exist on disk",
            ))
            continue
        diagnostics.extend(_check_vfx_schema2_effect(eff_rel, validated_deps[eff_rel].read_bytes()))

    return _summarize(str(root))


def format_check_report(report: dict[str, Any]) -> str:
    """Render a concise human-readable preflight report with file:line diagnostics."""
    lines = [f"NovaEngine Preflight Check: {report['project']}"]
    for cat in _CHECK_CATEGORIES:
        info = report["checks"][cat]
        badge = "PASS" if info["ok"] else "FAIL"
        suffix = f" ({info['errors']} errors, {info['warnings']} warnings)" if (info["errors"] or info["warnings"]) else ""
        lines.append(f"  [{badge}] {cat}{suffix}")
    if report["diagnostics"]:
        lines.append("")
        for diag in report["diagnostics"]:
            loc = diag["file"]
            if diag.get("line") is not None:
                loc += f":{diag['line']}"
                if diag.get("column") is not None:
                    loc += f":{diag['column']}"
            lines.append(f"  {loc}: {diag['severity']} [{diag['code']}] {diag['message']}")
            if diag.get("hint"):
                lines.append(f"    hint: {diag['hint']}")
    verdict = "PASS" if report["ok"] else "FAIL"
    lines.append(f"Result: {verdict} ({report['errorCount']} errors, {report['warningCount']} warnings)")
    return "\n".join(lines)
