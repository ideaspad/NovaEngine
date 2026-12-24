"""NovaEngine offline project builder CLI (PKG-01..04, EXPORT-01..08, REL-04, C25 DX).

Subcommands:
  nova_build.py init          <out-dir> --name <game_id> [--template minimal|starter-2d] [--force]
  nova_build.py plugin-init   <out-dir> --name <plugin_id> [--force] [--json]
  nova_build.py vfx-init      <out-file> --preset burst_sparks|smoke_plume|hit_flash|weapon_trail [--force] [--json]
  nova_build.py doctor        [--json]
  nova_build.py check         --project <dir> [--json]
  nova_build.py dev           --project <dir> [--interval 0.5] [--once] [--json]
  nova_build.py vfx-preflight --project <dir> [--effect <path>] [--json]
  nova_build.py shader-inspect <file.nvsh> [--json]
  nova_build.py i18n          audit|pseudo|export-pack|import-pack ...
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
import os
from pathlib import Path
import re
import sys
from typing import Any

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
# With Python's safe-path mode, another checkout can precede HERE on PYTHONPATH.
if not sys.path or sys.path[0] != str(HERE):
    sys.path.insert(0, str(HERE))

from nova_builder.crypto import sha256_hex
from nova_builder.dev_watch import (
    DevWatchError,
    format_vfx_preflight_report,
    run_dev_watch,
    run_vfx_preflight,
)
from nova_builder.doctor import format_doctor_report, run_doctor
from nova_builder.locale_graph import (
    FIXED_LOCALES,
    audit_locale_tables,
    export_translator_pack_json,
    generate_pseudo_locale_csv,
    import_translator_pack_json,
    parse_locale_csv,
)
from nova_builder.manifest import diff_builds, generate_release_checklist, validate_manifest
from nova_builder.path_safety import PathTraversalError, safe_join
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
from nova_builder.shader_inspect import (
    ShaderInspectError,
    format_shader_inspect_report,
    inspect_shader_package_file,
)

_LOCALE_TAG_RE = re.compile(r"[a-z]{2,3}(?:-[A-Z][a-z]{3})?(?:-(?:[A-Z]{2}|[0-9]{3}))?")


class I18nCliError(Exception):
    """Raised when `nova_build.py i18n` encounters invalid inputs, paths, or ADR-0022 violations."""

    def __init__(self, code: str, message: str, details: dict[str, Any] | None = None):
        super().__init__(message)
        self.code = code
        self.message = message
        self.details = details or {}


def _assert_outside_engine_repo_file(
    out_path: Path,
    repo_root: Path,
    *,
    subject: str,
    force: bool,
) -> Path:
    """Enforce ADR-0022: generated i18n output artifacts must stay strictly outside the engine repo."""
    raw_out = Path(out_path)
    if raw_out.is_symlink():
        raise I18nCliError(
            "target_symlink_rejected",
            f"Target {subject} path '{raw_out}' must not be a symlink",
            {"outPath": str(raw_out)},
        )
    norm_out = Path(os.path.normcase(os.path.realpath(raw_out)))
    norm_repo = Path(os.path.normcase(os.path.realpath(repo_root)))
    if norm_out == norm_repo or norm_out.is_relative_to(norm_repo):
        raise I18nCliError(
            "inside_engine_repo",
            f"Refusing to write {subject} inside NovaEngine repository '{repo_root}' (ADR-0022). "
            "Choose an output path outside the engine repo.",
            {"outPath": str(raw_out), "repoRoot": str(repo_root), "adr": "ADR-0022"},
        )
    if raw_out.exists():
        if raw_out.is_dir():
            raise I18nCliError(
                "target_is_directory",
                f"Target {subject} path '{raw_out}' is an existing directory; pass a file path.",
                {"outPath": str(raw_out)},
            )
        if not force:
            raise I18nCliError(
                "target_file_exists",
                f"Target file '{raw_out}' already exists. Pass --force to overwrite.",
                {"outPath": str(raw_out)},
            )
    return raw_out


def _load_project_locales(project_dir: Path) -> dict[str, Any]:
    """Load nova.project.json locale table registrations and determine the project's base locale."""
    raw_proj = Path(project_dir)
    if raw_proj.is_file() and raw_proj.name == "nova.project.json":
        project_root = raw_proj.parent.resolve()
        manifest_path = raw_proj.resolve()
    else:
        if not raw_proj.is_dir():
            raise I18nCliError(
                "missing_project_dir",
                f"Project directory '{raw_proj}' does not exist or is not a directory",
                {"project": str(raw_proj)},
            )
        project_root = raw_proj.resolve()
        manifest_path = project_root / "nova.project.json"
    if not manifest_path.is_file() or manifest_path.is_symlink():
        raise I18nCliError(
            "missing_project_manifest",
            f"Missing nova.project.json in '{project_root}'",
            {"project": str(project_root)},
        )
    try:
        project_cfg = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    except (OSError, json.JSONDecodeError) as exc:
        raise I18nCliError(
            "invalid_project_manifest",
            f"Failed to parse nova.project.json: {exc}",
            {"project": str(project_root)},
        ) from exc
    if not isinstance(project_cfg, dict):
        raise I18nCliError(
            "invalid_project_manifest",
            "nova.project.json root must be a JSON object",
            {"project": str(project_root)},
        )

    loc_cfg = project_cfg.get("locales", {})
    if loc_cfg is None:
        loc_cfg = {}
    if not isinstance(loc_cfg, dict):
        raise I18nCliError(
            "invalid_locales_config",
            "nova.project.json 'locales' must be a JSON object mapping locale tags to CSV paths",
            {"project": str(project_root)},
        )
    locale_files: dict[str, str] = {}
    for tag, rel in loc_cfg.items():
        if not isinstance(tag, str) or not isinstance(rel, str):
            raise I18nCliError(
                "invalid_locales_config",
                f"Locale entry {tag!r} must map string tag to string relative CSV path",
                {"project": str(project_root)},
            )
        locale_files[tag] = rel

    deps = project_cfg.get("requiredProjectFiles", [])
    if isinstance(deps, list):
        for tag in FIXED_LOCALES.values():
            if tag not in locale_files:
                matches = [
                    p for p in deps
                    if isinstance(p, str) and p.rsplit("/", 1)[-1].lower() == f"{tag.lower()}.csv"
                ]
                if len(matches) == 1:
                    locale_files[tag] = matches[0]

    if not locale_files:
        raise I18nCliError(
            "no_locales_configured",
            "Project declares no locale CSV tables in nova.project.json",
            {"project": str(project_root)},
        )

    locale_paths: dict[str, Path] = {}
    for tag, rel in sorted(locale_files.items()):
        try:
            full = safe_join(project_root, rel, label=f"locale '{tag}' CSV")
        except PathTraversalError as exc:
            raise I18nCliError("unsafe_locale_path", str(exc), {"locale": tag, "path": rel}) from exc
        locale_paths[tag] = full

    r2d = project_cfg.get("runtime2d")
    r2d = r2d if isinstance(r2d, dict) else {}
    base_locale: str | None = None
    graph_rel = r2d.get("localeFallbackGraphJson")
    if isinstance(graph_rel, str):
        try:
            graph_path = safe_join(project_root, graph_rel, label="localeFallbackGraphJson")
            if graph_path.is_file():
                graph_obj = json.loads(graph_path.read_text(encoding="utf-8-sig"))
                if isinstance(graph_obj, dict):
                    cand = graph_obj.get("defaultLocale")
                    if isinstance(cand, str) and cand in locale_files:
                        base_locale = cand
        except (PathTraversalError, OSError, json.JSONDecodeError):
            pass
    if base_locale is None:
        cand = r2d.get("initialLocale")
        if isinstance(cand, str) and cand in locale_files:
            base_locale = cand
    if base_locale is None:
        for preferred in ("en", "en-US", "zh-Hans"):
            if preferred in locale_files:
                base_locale = preferred
                break
    if base_locale is None:
        base_locale = sorted(locale_files)[0]

    return {
        "projectRoot": project_root,
        "manifest": project_cfg,
        "localeFiles": locale_files,
        "localePaths": locale_paths,
        "baseLocale": base_locale,
    }


def _format_i18n_audit_report(result: dict[str, Any]) -> str:
    status = "PASS" if result["ok"] else "FAIL"
    lines = [
        f"NovaEngine i18n Audit: {status} "
        f"(base={result['baseLocale']}, keys={result['baseKeyCount']}, "
        f"errors={result['errorCount']}, missingRefs={result['missingReferencedKeyCount']})",
    ]
    for tag, stats in sorted(result["locales"].items()):
        pct = stats["coverageRate"] * 100.0
        lines.append(
            f"  - {tag}: {stats['presentKeys']}/{stats['totalKeys']} "
            f"({pct:.1f}% coverage, {len(stats['untranslatedKeys'])} untranslated, "
            f"{len(stats['sameAsBaseKeys'])} same-as-base, {len(stats['extraKeys'])} extra)"
        )
    if result["placeholderIssues"]:
        lines.append(f"Placeholder errors ({len(result['placeholderIssues'])}):")
        for issue in result["placeholderIssues"]:
            loc_file = result["localeFiles"].get(issue["locale"], issue["locale"])
            line_no = issue.get("line") or 1
            lines.append(f"  [error] {loc_file}:{line_no} {issue['key']}: {issue['message']}")
    if result["missingReferencedKeys"]:
        lines.append(f"Missing referenced keys ({len(result['missingReferencedKeys'])}):")
        for ref in result["missingReferencedKeys"]:
            lines.append(
                f"  [warning] {ref['file']}:{ref['line']} {ref['key']} ({ref['kind']}) not defined in locale tables"
            )
    return "\n".join(lines)


def _format_i18n_pseudo_report(result: dict[str, Any]) -> str:
    rtl_label = "yes" if result["pseudoRtl"] else "no"
    return "\n".join([
        f"Generated pseudo-locale CSV from '{result['sourceLocale']}' ({result['sourceFile']})",
        f"Output: {result['outFile']} ({result['entryCount']} entries, {result['bytes']} bytes)",
        f"Options: expansion={result['expansionPercent']:g}%, rtl={rtl_label}",
    ])


def _format_i18n_export_pack_report(result: dict[str, Any]) -> str:
    return "\n".join([
        f"Exported translator pack ({result['baseLocale']} -> {result['targetLocale']})",
        f"Output: {result['outFile']} ({result['entryCount']} entries: "
        f"{result['translatedCount']} translated, {result['untranslatedCount']} untranslated)",
    ])


def _format_i18n_import_pack_report(result: dict[str, Any]) -> str:
    status = "PASS" if result["ok"] else "CONFLICTS"
    lines = [
        f"Imported translator pack into '{result['targetLocale']}' ({result['targetFile']}): {status}",
        f"Summary: +{len(result['addedKeys'])} added, ~{len(result['updatedKeys'])} updated, "
        f"={len(result['unchangedKeys'])} unchanged, skipped={len(result['skippedKeys'])}, "
        f"conflicts={len(result['conflicts'])} (unresolved={result['unresolvedConflictCount']})",
    ]
    for conflict in result["conflicts"]:
        lines.append(f"  [conflict] {conflict['key']}: {conflict['message']}")
    for issue in result["placeholderIssues"]:
        lines.append(f"  [placeholder] {issue['key']}: {issue['message']}")
    return "\n".join(lines)


def _run_i18n_audit(project_dir: Path, *, base_locale: str | None = None) -> tuple[int, dict[str, Any]]:
    proj = _load_project_locales(project_dir)
    locale_paths: dict[str, Path] = proj["localePaths"]
    locale_files: dict[str, str] = proj["localeFiles"]

    for tag, path in sorted(locale_paths.items()):
        if not path.is_file():
            raise I18nCliError(
                "missing_locale_file",
                f"Configured locale '{tag}' file '{locale_files[tag]}' does not exist",
                {"locale": tag, "path": locale_files[tag]},
            )

    selected_base = base_locale or proj["baseLocale"]
    if selected_base not in locale_paths:
        raise I18nCliError(
            "unknown_locale",
            f"Base locale {selected_base!r} is not configured in project locales {sorted(locale_paths)}",
            {"baseLocale": selected_base, "locales": sorted(locale_paths)},
        )

    try:
        report = audit_locale_tables(
            locale_paths,
            base_locale=selected_base,
            project_root=proj["projectRoot"],
        )
    except (OSError, ValueError) as exc:
        raise I18nCliError("invalid_locale_csv", str(exc), {"project": str(proj["projectRoot"])}) from exc

    error_count = len(report["placeholderIssues"])
    cli_report = {
        **report,
        "ok": error_count == 0,
        "errorCount": error_count,
        "missingReferencedKeyCount": len(report["missingReferencedKeys"]),
        "project": str(proj["projectRoot"]),
        "localeFiles": dict(sorted(locale_files.items())),
    }
    return (0 if error_count == 0 else 1), cli_report


def _run_i18n_pseudo(
    project_dir: Path,
    out_path: Path,
    *,
    locale: str | None = None,
    expansion: float = 35.0,
    rtl: bool = False,
    force: bool = False,
) -> tuple[int, dict[str, Any]]:
    raw_out = _assert_outside_engine_repo_file(out_path, REPO_ROOT, subject="pseudo-locale CSV", force=force)
    proj = _load_project_locales(project_dir)
    locale_paths: dict[str, Path] = proj["localePaths"]
    locale_files: dict[str, str] = proj["localeFiles"]

    src_locale = locale or proj["baseLocale"]
    if src_locale not in locale_paths:
        raise I18nCliError(
            "unknown_locale",
            f"Source locale {src_locale!r} is not configured in project locales {sorted(locale_paths)}",
            {"locale": src_locale, "locales": sorted(locale_paths)},
        )
    src_path = locale_paths[src_locale]
    if not src_path.is_file():
        raise I18nCliError(
            "missing_locale_file",
            f"Source locale '{src_locale}' file '{locale_files[src_locale]}' does not exist",
            {"locale": src_locale, "path": locale_files[src_locale]},
        )

    try:
        pseudo_csv = generate_pseudo_locale_csv(
            src_path,
            expansion_percent=expansion,
            pseudo_rtl=rtl,
        )
        entry_count = len(parse_locale_csv(pseudo_csv))
    except (OSError, ValueError) as exc:
        raise I18nCliError("invalid_pseudo_options", str(exc), {"locale": src_locale}) from exc

    raw_out.parent.mkdir(parents=True, exist_ok=True)
    raw_out.write_text(pseudo_csv, encoding="utf-8", newline="\n")
    resolved_out = raw_out.resolve()
    written_bytes = resolved_out.read_bytes()

    return 0, {
        "ok": True,
        "project": str(proj["projectRoot"]),
        "sourceLocale": src_locale,
        "sourceFile": locale_files[src_locale],
        "outFile": str(resolved_out),
        "expansionPercent": float(expansion),
        "pseudoRtl": bool(rtl),
        "entryCount": entry_count,
        "bytes": len(written_bytes),
        "sha256": sha256_hex(written_bytes),
    }


def _run_i18n_export_pack(
    project_dir: Path,
    target_locale: str,
    out_path: Path,
    *,
    base_locale: str | None = None,
    only_untranslated: bool = False,
    force: bool = False,
) -> tuple[int, dict[str, Any]]:
    raw_out = _assert_outside_engine_repo_file(out_path, REPO_ROOT, subject="translator pack", force=force)
    proj = _load_project_locales(project_dir)
    locale_paths: dict[str, Path] = proj["localePaths"]
    locale_files: dict[str, str] = proj["localeFiles"]

    selected_base = base_locale or proj["baseLocale"]
    if selected_base not in locale_paths:
        raise I18nCliError(
            "unknown_locale",
            f"Base locale {selected_base!r} is not configured in project locales {sorted(locale_paths)}",
            {"baseLocale": selected_base, "locales": sorted(locale_paths)},
        )
    base_path = locale_paths[selected_base]
    if not base_path.is_file():
        raise I18nCliError(
            "missing_locale_file",
            f"Base locale '{selected_base}' file '{locale_files[selected_base]}' does not exist",
            {"locale": selected_base, "path": locale_files[selected_base]},
        )

    target_path: Path | None = None
    if target_locale in locale_paths:
        target_path = locale_paths[target_locale]
        if not target_path.is_file():
            raise I18nCliError(
                "missing_locale_file",
                f"Target locale '{target_locale}' file '{locale_files[target_locale]}' does not exist",
                {"locale": target_locale, "path": locale_files[target_locale]},
            )
    elif not isinstance(target_locale, str) or not _LOCALE_TAG_RE.fullmatch(target_locale):
        raise I18nCliError(
            "invalid_locale_tag",
            f"Invalid or noncanonical locale tag {target_locale!r}",
            {"locale": target_locale},
        )

    try:
        pack_text = export_translator_pack_json(
            base_path,
            target_path,
            base_locale=selected_base,
            target_locale=target_locale,
            only_untranslated=only_untranslated,
        )
    except (OSError, ValueError) as exc:
        raise I18nCliError("export_pack_failed", str(exc), {"targetLocale": target_locale}) from exc

    raw_out.parent.mkdir(parents=True, exist_ok=True)
    raw_out.write_text(pack_text, encoding="utf-8", newline="\n")
    resolved_out = raw_out.resolve()
    written_bytes = resolved_out.read_bytes()
    pack_obj = json.loads(pack_text)
    entries = pack_obj.get("entries", [])
    translated_count = sum(1 for e in entries if e.get("status") == "translated")
    untranslated_count = len(entries) - translated_count

    return 0, {
        "ok": True,
        "project": str(proj["projectRoot"]),
        "baseLocale": selected_base,
        "targetLocale": target_locale,
        "targetFile": locale_files.get(target_locale),
        "onlyUntranslated": bool(only_untranslated),
        "outFile": str(resolved_out),
        "entryCount": len(entries),
        "translatedCount": translated_count,
        "untranslatedCount": untranslated_count,
        "bytes": len(written_bytes),
        "sha256": sha256_hex(written_bytes),
    }


def _run_i18n_import_pack(
    project_dir: Path,
    pack_path: Path,
    *,
    locale: str | None = None,
    allow_conflicts: bool = False,
) -> tuple[int, dict[str, Any]]:
    raw_pack = Path(pack_path)
    if not raw_pack.is_file():
        raise I18nCliError(
            "missing_translator_pack",
            f"Translator pack '{raw_pack}' does not exist or is not a file",
            {"pack": str(raw_pack)},
        )
    try:
        pack_obj = json.loads(raw_pack.read_text(encoding="utf-8-sig"))
    except (OSError, json.JSONDecodeError) as exc:
        raise I18nCliError(
            "invalid_translator_pack",
            f"Failed to parse translator pack '{raw_pack}': {exc}",
            {"pack": str(raw_pack)},
        ) from exc
    if not isinstance(pack_obj, dict):
        raise I18nCliError(
            "invalid_translator_pack",
            "Translator pack root must be a JSON object",
            {"pack": str(raw_pack)},
        )

    proj = _load_project_locales(project_dir)
    locale_paths: dict[str, Path] = proj["localePaths"]
    locale_files: dict[str, str] = proj["localeFiles"]

    target_locale = locale or pack_obj.get("targetLocale")
    if not isinstance(target_locale, str) or target_locale not in locale_paths:
        raise I18nCliError(
            "unknown_target_locale",
            f"Target locale {target_locale!r} is not configured in project locales {sorted(locale_paths)}",
            {"targetLocale": target_locale, "locales": sorted(locale_paths)},
        )
    target_path = locale_paths[target_locale]
    if target_path.is_symlink():
        raise I18nCliError(
            "target_symlink_rejected",
            f"Target locale CSV '{target_path}' must not be a symlink",
            {"targetLocale": target_locale, "targetFile": locale_files[target_locale]},
        )

    pack_base = pack_obj.get("baseLocale")
    base_locale = pack_base if isinstance(pack_base, str) and pack_base in locale_paths else proj["baseLocale"]
    base_path = locale_paths.get(base_locale)
    if base_path is not None and not base_path.is_file():
        base_path = None

    try:
        res = import_translator_pack_json(
            pack_obj,
            current_target_table=target_path if target_path.is_file() else None,
            current_base_table=base_path,
            overwrite_conflicts=allow_conflicts,
        )
    except (OSError, ValueError) as exc:
        raise I18nCliError("invalid_translator_pack", str(exc), {"pack": str(raw_pack)}) from exc

    written = False
    if res["appliedCount"] > 0 or not target_path.exists():
        target_path.parent.mkdir(parents=True, exist_ok=True)
        target_path.write_text(res["mergedCsv"], encoding="utf-8", newline="\n")
        written = True

    unresolved_count = sum(1 for c in res["conflicts"] if not c.get("applied", False))
    cli_ok = unresolved_count == 0

    return (0 if cli_ok else 1), {
        "ok": cli_ok,
        "project": str(proj["projectRoot"]),
        "packFile": str(raw_pack.resolve()),
        "baseLocale": res["baseLocale"],
        "targetLocale": target_locale,
        "targetFile": locale_files[target_locale],
        "written": written,
        "allowConflicts": bool(allow_conflicts),
        "appliedCount": res["appliedCount"],
        "addedKeys": res["addedKeys"],
        "updatedKeys": res["updatedKeys"],
        "unchangedKeys": res["unchangedKeys"],
        "skippedKeys": res["skippedKeys"],
        "conflicts": res["conflicts"],
        "unresolvedConflictCount": unresolved_count,
        "placeholderIssues": res["placeholderIssues"],
    }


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

    p_sh_ins = sub.add_parser(
        "shader-inspect",
        help="Inspect an NVSH v1 (SPIR-V/GLSL/DXIL/Auto) or NVSH v2 (Metal/MTLB) binary shader package",
    )
    p_sh_ins.add_argument("nvsh_file", type=Path, help="Path to the .nvsh shader package binary")
    p_sh_ins.add_argument("--json", action="store_true", dest="as_json", help="Emit structured JSON summary")

    p_i18n = sub.add_parser(
        "i18n",
        help="Localization authoring audit, deterministic pseudo-locale CSV, and translator pack export/import",
    )
    i18n_sub = p_i18n.add_subparsers(dest="i18n_command", required=True)

    p_i18n_audit = i18n_sub.add_parser(
        "audit",
        help="Audit project locale coverage, placeholder parity, and .rml/.das key references",
    )
    p_i18n_audit.add_argument("--project", type=Path, required=True, help="Directory containing nova.project.json")
    p_i18n_audit.add_argument("--base-locale", default=None, help="Optional base locale tag override")
    p_i18n_audit.add_argument("--json", action="store_true", dest="as_json", help="Emit structured JSON report")

    p_i18n_pseudo = i18n_sub.add_parser(
        "pseudo",
        help="Generate a deterministic pseudo-locale CSV outside the NovaEngine repository (ADR-0022)",
    )
    p_i18n_pseudo.add_argument("--project", type=Path, required=True, help="Directory containing nova.project.json")
    p_i18n_pseudo.add_argument("--out", type=Path, required=True, help="Output CSV path outside the NovaEngine repo")
    p_i18n_pseudo.add_argument("--locale", default=None, help="Optional source locale tag (defaults to base locale)")
    p_i18n_pseudo.add_argument(
        "--expansion", type=float, default=35.0,
        help="Deterministic string length expansion percentage >= 0 (default: 35)",
    )
    p_i18n_pseudo.add_argument("--rtl", action="store_true", help="Wrap output with Unicode BiDi pseudo-RTL markers")
    p_i18n_pseudo.add_argument("--force", action="store_true", help="Allow overwriting an existing output file")
    p_i18n_pseudo.add_argument("--json", action="store_true", dest="as_json", help="Emit structured JSON output")

    p_i18n_export = i18n_sub.add_parser(
        "export-pack",
        help="Export a deterministic JSON Translator Pack outside the NovaEngine repository (ADR-0022)",
    )
    p_i18n_export.add_argument("--project", type=Path, required=True, help="Directory containing nova.project.json")
    p_i18n_export.add_argument("--locale", required=True, help="Target locale tag to export")
    p_i18n_export.add_argument("--out", type=Path, required=True, help="Output pack JSON path outside NovaEngine repo")
    p_i18n_export.add_argument("--base-locale", default=None, help="Optional base locale tag override")
    p_i18n_export.add_argument(
        "--only-untranslated", action="store_true",
        help="Export only missing or empty target locale entries",
    )
    p_i18n_export.add_argument("--force", action="store_true", help="Allow overwriting an existing output file")
    p_i18n_export.add_argument("--json", action="store_true", dest="as_json", help="Emit structured JSON output")

    p_i18n_import = i18n_sub.add_parser(
        "import-pack",
        help="Import a JSON Translator Pack into a project locale CSV with conflict detection",
    )
    p_i18n_import.add_argument("--project", type=Path, required=True, help="Directory containing nova.project.json")
    p_i18n_import.add_argument("--pack", type=Path, required=True, help="Input JSON translator pack path")
    p_i18n_import.add_argument("--locale", default=None, help="Optional target locale override (defaults to pack)")
    p_i18n_import.add_argument(
        "--allow-conflicts", action="store_true",
        help="Overwrite conflicting target entries and exit 0 even when conflicts are detected",
    )
    p_i18n_import.add_argument("--json", action="store_true", dest="as_json", help="Emit structured JSON output")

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
        if args.command == "shader-inspect":
            res = inspect_shader_package_file(args.nvsh_file)
            if args.as_json:
                print(json.dumps(res, indent=2, sort_keys=True))
            else:
                print(format_shader_inspect_report(res))
            return 0 if res["ok"] else 1
        if args.command == "i18n":
            if args.i18n_command == "audit":
                rc, res = _run_i18n_audit(args.project, base_locale=args.base_locale)
                if args.as_json:
                    print(json.dumps(res, indent=2, sort_keys=True, ensure_ascii=False))
                else:
                    print(_format_i18n_audit_report(res))
                return rc
            if args.i18n_command == "pseudo":
                rc, res = _run_i18n_pseudo(
                    args.project,
                    args.out,
                    locale=args.locale,
                    expansion=args.expansion,
                    rtl=args.rtl,
                    force=args.force,
                )
                if args.as_json:
                    print(json.dumps(res, indent=2, sort_keys=True, ensure_ascii=False))
                else:
                    print(_format_i18n_pseudo_report(res))
                return rc
            if args.i18n_command == "export-pack":
                rc, res = _run_i18n_export_pack(
                    args.project,
                    args.locale,
                    args.out,
                    base_locale=args.base_locale,
                    only_untranslated=args.only_untranslated,
                    force=args.force,
                )
                if args.as_json:
                    print(json.dumps(res, indent=2, sort_keys=True, ensure_ascii=False))
                else:
                    print(_format_i18n_export_pack_report(res))
                return rc
            if args.i18n_command == "import-pack":
                rc, res = _run_i18n_import_pack(
                    args.project,
                    args.pack,
                    locale=args.locale,
                    allow_conflicts=args.allow_conflicts,
                )
                if args.as_json:
                    print(json.dumps(res, indent=2, sort_keys=True, ensure_ascii=False))
                else:
                    print(_format_i18n_import_pack_report(res))
                return rc
            return 2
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
    except ShaderInspectError as exc:
        err = {"ok": False, "stage": "shader-inspect", "code": exc.code, "message": exc.message, "details": exc.details}
        print(json.dumps(err, indent=2, sort_keys=True), file=sys.stderr)
        return 2
    except I18nCliError as exc:
        err = {"ok": False, "stage": "i18n", "code": exc.code, "message": exc.message, "details": exc.details}
        print(json.dumps(err, indent=2, sort_keys=True), file=sys.stderr)
        return 2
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
