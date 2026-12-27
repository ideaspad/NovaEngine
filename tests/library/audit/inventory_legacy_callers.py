"""Read-only SPEC-010 LBAUDIT-02 legacy production caller inventory tool.

Scans CMakeLists.txt, shells/, templates/, tools/, tests/, and engine/ for
references to legacy production entry points:
  - engine/runtime_2d/
  - engine/modules/dascript/
  - templates/web/
  - templates/native/

Emits a deterministic JSON and/or Markdown retirement checklist mapping each
discovered caller to its SPEC-010 replacement status, governing work items,
on-disk replacement coverage, and retirement blockers. Strictly read-only on
the scanned repository; pure Python 3.11+ standard library only.
"""
from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import stat
import sys
from typing import Any

SCHEMA_VERSION = "nova.library.audit.legacy_callers.v1"

DEFAULT_SCAN_ROOTS: tuple[str, ...] = (
    "CMakeLists.txt",
    "shells",
    "templates",
    "tools",
    "tests",
    "engine",
)

LEGACY_ENTRY_POINTS: tuple[str, ...] = (
    "engine/runtime_2d/",
    "engine/modules/dascript/",
    "templates/web/",
    "templates/native/",
)

DEFAULT_EXCLUDED_PREFIXES: tuple[str, ...] = (
    "tests/library/audit/",
)

LIB_PROTECTED_PREFIXES: tuple[str, ...] = (
    "engine/library/",
    "engine/asset/library/",
    "engine/scene/library/",
    "engine/rendering/library/",
    "engine/scripting/language/",
    "engine/extension/",
    "engine/reflection/",
    "engine/modules/coreclr/",
    "engine/modules/managed/",
    "engine/bridges/trace/",
    "engine/bridges/dev_session/",
    "engine/bridges/registration/",
    "engine/bridges/resources/",
    "engine/bridges/scene/",
    "shells/windows_dx12/library/",
    "shells/web/library/",
    "shells/android/library/",
    "shells/ios/library/",
    "templates/library/",
    "tests/library/",
)

# Directories skipped during traversal to remain read-only, fast, and deterministic.
_SKIP_DIR_NAMES: frozenset[str] = frozenset({
    ".git",
    "__pycache__",
    ".pytest_cache",
    ".mypy_cache",
    ".ruff_cache",
    "node_modules",
    ".vs",
    ".vscode",
    "build",
    "out",
})

# Binary extensions that cannot contain source/build references.
_BINARY_EXTENSIONS: frozenset[str] = frozenset({
    ".a",
    ".apk",
    ".bin",
    ".bmp",
    ".dll",
    ".dylib",
    ".exe",
    ".gif",
    ".ico",
    ".ipa",
    ".jar",
    ".jpeg",
    ".jpg",
    ".lib",
    ".o",
    ".obj",
    ".otf",
    ".pak",
    ".pdb",
    ".pdf",
    ".png",
    ".pyc",
    ".pyo",
    ".so",
    ".spv",
    ".ttf",
    ".wasm",
    ".webp",
    ".woff",
    ".woff2",
    ".zip",
})

# Fallback SPEC-010 work-item statuses used only when specs/010-library/work.md
# is absent (e.g. synthetic unit-test repositories).
DEFAULT_SPEC010_WORK_STATUSES: dict[str, str] = {
    "LBBASE-01": "Done",
    "LBBASE-02": "Done",
    "LBFRAME-01": "Done",
    "LBFRAME-02": "Done",
    "LBFRAME-03": "Done",
    "LBMOD-01": "Done",
    "LBMOD-02": "Done",
    "LBTYPE-01": "Done",
    "LBTYPE-02": "Done",
    "LBWORLD-01": "Done",
    "LBWORLD-02": "Done",
    "LBWORLD-03": "Done",
    "LBLANG-01": "Done",
    "LBLANG-02": "Done",
    "LBLANG-03": "Done",
    "LBPORT-01": "Done",
    "LBPORT-02": "Blocked",
    "LBPORT-03": "Planned",
    "LBPORT-04": "Blocked",
    "LBPORT-05": "Done",
    "LBASSET-01": "Done",
    "LBASSET-02": "Done",
    "LBCOOK-01": "Done",
    "LBCOOK-02": "Done",
    "LBCOOK-03": "Done",
    "LBRES-01": "Done",
    "LBRES-02": "Done",
    "LBRES-03": "Done",
    "LBDEV-01": "Done",
    "LBDEV-02": "Done",
    "LBTRACE-01": "Done",
    "LBTRACE-02": "Done",
    "LBSHIP-01": "Done",
    "LBSHIP-02": "Planned",
    "LBSHIP-03": "Done",
    "LBSHIP-04": "Planned",
    "LBSHIP-05": "Planned",
    "LBAUDIT-01": "Planned",
    "LBAUDIT-02": "Planned",
}

ALL_PLATFORM_GATE_ITEMS: tuple[str, ...] = (
    "LBPORT-01",
    "LBPORT-02",
    "LBPORT-03",
    "LBPORT-04",
    "LBPORT-05",
    "LBSHIP-01",
    "LBSHIP-02",
    "LBSHIP-03",
    "LBSHIP-04",
    "LBSHIP-05",
)


@dataclass(frozen=True)
class DetectionRule:
    rule_id: str
    legacy_entry: str
    reference_kind: str
    pattern: re.Pattern[str]


DETECTION_RULES: tuple[DetectionRule, ...] = (
    # engine/runtime_2d/
    DetectionRule(
        rule_id="path_runtime_2d",
        legacy_entry="engine/runtime_2d/",
        reference_kind="script_or_tool_path",
        pattern=re.compile(r"engine[/\\]runtime_2d(?:/|\\|\b)"),
    ),
    DetectionRule(
        rule_id="py_join_runtime_2d",
        legacy_entry="engine/runtime_2d/",
        reference_kind="script_or_tool_path",
        pattern=re.compile(
            r"""(?:["']engine["']\s*/\s*["']runtime_2d["']|os\.path\.join\([^)]*["']runtime_2d["'])"""
        ),
    ),
    DetectionRule(
        rule_id="cmake_runtime_2d",
        legacy_entry="engine/runtime_2d/",
        reference_kind="build_wiring",
        pattern=re.compile(
            r"\b(?:NOVA_BUILD_RUNTIME_2D|NOVA_RUNTIME_2D_ENABLE_[A-Z0-9_]+|"
            r"nova_runtime_2d(?:_script_das)?|libnova_runtime_2d\.a)\b"
        ),
    ),
    DetectionRule(
        rule_id="include_runtime_2d",
        legacy_entry="engine/runtime_2d/",
        reference_kind="header_include",
        pattern=re.compile(
            r"""#\s*include\s*[<"](?:(?:nova/)?runtime_2d/|"""
            r"""(?:runtime_app|runtime2d_types|runtime_asset_api|runtime_app_internal)\.hpp[">])"""
        ),
    ),
    # engine/modules/dascript/
    DetectionRule(
        rule_id="path_dascript",
        legacy_entry="engine/modules/dascript/",
        reference_kind="script_or_tool_path",
        pattern=re.compile(r"(?:engine|\.\.)[/\\]modules[/\\]dascript(?:/|\\|\b)"),
    ),
    DetectionRule(
        rule_id="py_join_dascript",
        legacy_entry="engine/modules/dascript/",
        reference_kind="script_or_tool_path",
        pattern=re.compile(
            r"""(?:["']modules["']\s*/\s*["']dascript["']|os\.path\.join\([^)]*["']dascript["'])"""
        ),
    ),
    DetectionRule(
        rule_id="cmake_dascript",
        legacy_entry="engine/modules/dascript/",
        reference_kind="build_wiring",
        pattern=re.compile(
            r"\b(?:NOVA_BUILD_DASCRIPT|NOVA_BUILD_DAS_NANO|"
            r"NOVA_RUNTIME_2D_ENABLE_DASCRIPT|DASCRIPT_DIR|"
            r"nova_dascript|nova_das_nano|libnova_dascript\.a|"
            r"libnova_runtime_2d_script_das\.a)\b"
        ),
    ),
    DetectionRule(
        rule_id="include_dascript",
        legacy_entry="engine/modules/dascript/",
        reference_kind="header_include",
        pattern=re.compile(
            r"""#\s*include\s*[<"][^">]*(?:(?:dascript_language|dascript_reload|"""
            r"""dascript_diagnostics|dascript_vm)\.hpp|modules/dascript/)"""
        ),
    ),
    # templates/web/
    DetectionRule(
        rule_id="path_templates_web",
        legacy_entry="templates/web/",
        reference_kind="template_reference",
        pattern=re.compile(r"templates[/\\]web(?:/|\\|\b)"),
    ),
    DetectionRule(
        rule_id="py_join_templates_web",
        legacy_entry="templates/web/",
        reference_kind="template_reference",
        pattern=re.compile(
            r"""(?:["']templates["']\s*/\s*["']web["']|"""
            r"""os\.path\.join\([^)]*["']templates["']\s*,\s*["']web["'])"""
        ),
    ),
    DetectionRule(
        rule_id="artifact_templates_web",
        legacy_entry="templates/web/",
        reference_kind="template_reference",
        pattern=re.compile(
            r"\b(?:runtime2d_CMakeLists\.txt\.tmpl|runtime2d_main\.cpp\.tmpl|"
            r"runtime2d_host\.js\.tmpl|runtime2d_index\.html\.tmpl|"
            r"runtime2d_nano_aot_host\.(?:cpp|hpp)(?:\.tmpl)?|"
            r"runtime2d_nano_aot_module\.das)\b"
        ),
    ),
    # templates/native/
    DetectionRule(
        rule_id="path_templates_native",
        legacy_entry="templates/native/",
        reference_kind="template_reference",
        pattern=re.compile(r"templates[/\\]native(?:/|\\|\b)"),
    ),
    DetectionRule(
        rule_id="py_join_templates_native",
        legacy_entry="templates/native/",
        reference_kind="template_reference",
        pattern=re.compile(
            r"""(?:["']templates["']\s*/\s*["']native["']|"""
            r"""os\.path\.join\([^)]*["']templates["']\s*,\s*["']native["'])"""
        ),
    ),
    DetectionRule(
        rule_id="cmake_or_artifact_templates_native",
        legacy_entry="templates/native/",
        reference_kind="build_wiring",
        pattern=re.compile(
            r"\b(?:NOVA_NATIVE_PACKAGE_DIR|nova_native_package|"
            r"native_package\.(?:cpp(?:\.tmpl)?|hpp|json))\b"
        ),
    ),
)

_PREFILTER_RE = re.compile(
    "|".join(f"(?:{rule.pattern.pattern})" for rule in DETECTION_RULES)
)
_RUNTIME2D_PRESENTATION_RE = re.compile(r"engine[/\\]runtime_2d[/\\]presentation(?:/|\\|\b)")
_RUNTIME2D_SHADERS_RE = re.compile(r"engine[/\\]runtime_2d[/\\]shaders(?:/|\\|\b)")
_WORK_TABLE_ROW_RE = re.compile(
    r"^\|\s*(LB[A-Z]+-\d{2})\s*\|[^|]*\|[^|]*\|[^|]*\|[^|]*\|[^|]*\|[^|]*\|\s*([A-Za-z]+)\s*\|"
)


class InventoryError(ValueError):
    """Raised when the inventory tool receives invalid arguments or roots."""


def _is_symlink_or_reparse(path: Path) -> bool:
    st = path.lstat()
    if stat.S_ISLNK(st.st_mode):
        return True
    attrs = getattr(st, "st_file_attributes", 0)
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    return bool(reparse_flag and (attrs & reparse_flag))


def _is_probably_binary(path: Path, sample_bytes: bytes) -> bool:
    if path.suffix.lower() in _BINARY_EXTENSIONS:
        return True
    return b"\x00" in sample_bytes[:4096]


def _normalize_rel_path(path: Path, repo_root: Path) -> str:
    return path.relative_to(repo_root).as_posix()


def load_spec010_work_statuses(repo_root: Path) -> tuple[dict[str, str], str]:
    """Read SPEC-010 sub-item statuses from specs/010-library/work.md if present."""
    work_md = repo_root / "specs" / "010-library" / "work.md"
    if not work_md.exists() or _is_symlink_or_reparse(work_md) or not work_md.is_file():
        return dict(DEFAULT_SPEC010_WORK_STATUSES), "builtin_defaults"

    statuses = dict(DEFAULT_SPEC010_WORK_STATUSES)
    parsed_any = False
    text = work_md.read_text(encoding="utf-8", errors="replace")
    for line in text.splitlines():
        match = _WORK_TABLE_ROW_RE.match(line.strip())
        if match:
            statuses[match.group(1)] = match.group(2)
            parsed_any = True
    if not parsed_any:
        return dict(DEFAULT_SPEC010_WORK_STATUSES), "builtin_defaults"
    return statuses, "specs/010-library/work.md"


def _iter_scan_files(
    repo_root: Path,
    scan_roots: tuple[str, ...],
    exclude_prefixes: tuple[str, ...],
) -> tuple[list[tuple[str, Path]], list[str], list[str]]:
    """Deterministically enumerate regular non-symlink text candidate files."""
    candidates: list[tuple[str, Path]] = []
    skipped_symlinks: list[str] = []
    missing_roots: list[str] = []

    for root_rel in scan_roots:
        norm_root = root_rel.replace("\\", "/").strip("/")
        if not norm_root or norm_root.startswith("..") or Path(norm_root).is_absolute():
            raise InventoryError(f"invalid scan root: {root_rel!r}")
        target = repo_root / norm_root
        if not target.exists():
            missing_roots.append(norm_root)
            continue
        if _is_symlink_or_reparse(target):
            skipped_symlinks.append(norm_root)
            continue
        if target.is_file():
            rel = _normalize_rel_path(target, repo_root)
            if not any(rel.startswith(prefix) for prefix in exclude_prefixes):
                candidates.append((rel, target))
            continue

        for dirpath, dirnames, filenames in os.walk(target, followlinks=False):
            current_dir = Path(dirpath)
            kept_dirs: list[str] = []
            for dname in sorted(dirnames):
                if dname in _SKIP_DIR_NAMES:
                    continue
                child_dir = current_dir / dname
                if _is_symlink_or_reparse(child_dir):
                    skipped_symlinks.append(_normalize_rel_path(child_dir, repo_root))
                    continue
                kept_dirs.append(dname)
            dirnames[:] = kept_dirs

            for fname in sorted(filenames):
                fpath = current_dir / fname
                rel = _normalize_rel_path(fpath, repo_root)
                if any(rel.startswith(prefix) for prefix in exclude_prefixes):
                    continue
                if _is_symlink_or_reparse(fpath):
                    skipped_symlinks.append(rel)
                    continue
                if not fpath.is_file():
                    continue
                candidates.append((rel, fpath))

    candidates.sort(key=lambda item: item[0])
    skipped_symlinks.sort()
    missing_roots.sort()
    return candidates, skipped_symlinks, missing_roots


def _owning_legacy_entry(rel_path: str) -> str | None:
    for entry in LEGACY_ENTRY_POINTS:
        if rel_path.startswith(entry):
            return entry
    return None


def _is_lib_protected(rel_path: str) -> bool:
    return any(rel_path.startswith(prefix) for prefix in LIB_PROTECTED_PREFIXES)


def _is_markdown_doc(rel_path: str) -> bool:
    return rel_path.lower().endswith(".md")


def _extract_matches(rel_path: str, text: str) -> dict[str, Any]:
    """Scan file lines against all detection rules and return structured hits."""
    if _PREFILTER_RE.search(text) is None:
        return {
            "legacy_entries": [],
            "rule_ids": [],
            "reference_kinds": [],
            "sub_targets": [],
            "matched_line_count": 0,
            "sample_matches": [],
        }

    is_doc = _is_markdown_doc(rel_path)
    legacy_entries: set[str] = set()
    rule_ids: set[str] = set()
    ref_kinds: set[str] = set()
    matched_lines: list[dict[str, Any]] = []
    matched_line_count = 0
    sub_targets: set[str] = set()

    for line_no, raw_line in enumerate(text.splitlines(), start=1):
        if _PREFILTER_RE.search(raw_line) is None:
            continue
        line_entries: set[str] = set()
        line_rules: set[str] = set()
        line_kinds: set[str] = set()
        for rule in DETECTION_RULES:
            if rule.pattern.search(raw_line):
                line_entries.add(rule.legacy_entry)
                line_rules.add(rule.rule_id)
                kind = "documentation_or_evidence" if is_doc else rule.reference_kind
                line_kinds.add(kind)

        if line_entries:
            matched_line_count += 1
            legacy_entries.update(line_entries)
            rule_ids.update(line_rules)
            ref_kinds.update(line_kinds)
            if _RUNTIME2D_PRESENTATION_RE.search(raw_line):
                sub_targets.add("engine/runtime_2d/presentation/")
            if _RUNTIME2D_SHADERS_RE.search(raw_line):
                sub_targets.add("engine/runtime_2d/shaders/")
            if len(matched_lines) < 25:
                matched_lines.append({
                    "line": line_no,
                    "legacy_entries": sorted(line_entries),
                    "rules": sorted(line_rules),
                    "snippet": raw_line.strip()[:160],
                })

    return {
        "legacy_entries": sorted(legacy_entries),
        "rule_ids": sorted(rule_ids),
        "reference_kinds": sorted(ref_kinds),
        "sub_targets": sorted(sub_targets),
        "matched_line_count": matched_line_count,
        "sample_matches": matched_lines,
    }


def _classify_domain_and_mapping(
    rel_path: str,
    legacy_entries: list[str],
    sub_targets: list[str],
    caller_scope: str,
) -> dict[str, Any]:
    """Map a caller path to its domain, SPEC-010 items, replacement paths, and rationale."""
    is_doc = _is_markdown_doc(rel_path)

    # 1. Protected SPEC-010 LIB surface leak check (non-documentation files).
    if _is_lib_protected(rel_path) and not is_doc:
        return {
            "caller_domain": "lib_surface",
            "spec010_items": ["LBAUDIT-01", "LBAUDIT-02"],
            "replacement_paths": ["engine/library/", "templates/library/"],
            "force_status": "violation_lib_leak",
            "retirement_action": "fix_lib_leak_immediately",
            "rationale": (
                "SPEC-010 LIB directory must remain isolated from legacy production "
                "entry points; remove this legacy dependency immediately."
            ),
        }

    # 2. Root CMakeLists.txt
    if rel_path == "CMakeLists.txt":
        return {
            "caller_domain": "build_root",
            "spec010_items": list(ALL_PLATFORM_GATE_ITEMS) + ["LBAUDIT-02"],
            "replacement_paths": [
                "cmake/library/",
                "engine/library/",
                "templates/library/windows/",
                "templates/library/web/",
                "templates/library/android/",
                "templates/library/ios/",
            ],
            "force_status": None,
            "needs_relocation": bool(sub_targets),
            "retirement_action": "decouple_or_relocate_before_retirement",
            "rationale": (
                "Root build still wires legacy options (NOVA_BUILD_RUNTIME_2D, "
                "NOVA_BUILD_DASCRIPT, NOVA_BUILD_DAS_NANO, NOVA_NATIVE_PACKAGE_DIR) "
                "and unconditional engine/runtime_2d/presentation/ subdirectories; "
                "retire legacy options after all four LIB platforms close and relocate "
                "shared presentation libraries out of engine/runtime_2d/."
            ),
        }

    # 3. Platform shells
    if rel_path.startswith("shells/windows_dx12/"):
        return {
            "caller_domain": "shell_windows",
            "spec010_items": ["LBPORT-01", "LBSHIP-01"],
            "replacement_paths": [
                "shells/windows_dx12/library/",
                "templates/library/windows/",
                "tools/project_builder/nova_builder/platform_windows.py",
            ],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "retire_after_lbaudit_gate",
            "rationale": (
                "Windows D3D12 + CoreCLR SPEC-010 library shell (LBSHIP-01) is Done; "
                "legacy Runtime2D/native_package host files can retire once TASK-010-14 opens."
            ),
        }

    if rel_path.startswith("shells/web/"):
        return {
            "caller_domain": "shell_web",
            "spec010_items": ["LBPORT-05", "LBSHIP-03", "LBPORT-02", "LBSHIP-05"],
            "replacement_paths": [
                "shells/web/library/",
                "templates/library/web/",
                "engine/modules/managed/web/",
                "tools/project_builder/nova_builder/platform_web.py",
            ],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "wait_for_spec010_prerequisites",
            "rationale": (
                "Desktop Web (LBSHIP-03) is Done; full legacy Web shell retirement waits "
                "for mobile browser physical-device sign-off (LBPORT-02, LBSHIP-05)."
            ),
        }

    if rel_path.startswith("shells/android/"):
        return {
            "caller_domain": "shell_android",
            "spec010_items": ["LBPORT-04", "LBSHIP-04"],
            "replacement_paths": [
                "shells/android/library/",
                "templates/library/android/",
                "engine/modules/managed/android/",
                "tools/project_builder/nova_builder/platform_android.py",
            ],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "wait_for_spec010_prerequisites",
            "rationale": (
                "Android LIB shell and templates exist on disk, but LBPORT-04 is Blocked "
                "and LBSHIP-04 awaits physical Android GLES3/Vulkan verification."
            ),
        }

    if rel_path.startswith("shells/ios/"):
        return {
            "caller_domain": "shell_ios",
            "spec010_items": ["LBPORT-03", "LBSHIP-02"],
            "replacement_paths": [
                "shells/ios/library/",
                "templates/library/ios/",
                "engine/modules/managed/ios/",
            ],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "wait_for_spec010_prerequisites",
            "rationale": (
                "iOS SPEC-010 managed and Metal library shell (LBPORT-03, LBSHIP-02) "
                "are still Planned with no shells/ios/library/ or templates/library/ios/ yet."
            ),
        }

    if rel_path.startswith("shells/headless/"):
        return {
            "caller_domain": "shell_headless",
            "spec010_items": ["LBFRAME-01", "LBDEV-01"],
            "replacement_paths": ["shells/headless/library_host.cpp"],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "retire_after_lbaudit_gate",
            "rationale": (
                "Headless SPEC-010 library host (shells/headless/library_host.cpp) is Done."
            ),
        }

    # 4. Templates
    if rel_path.startswith("templates/web/"):
        return {
            "caller_domain": "template_legacy_web",
            "spec010_items": ["LBCOOK-02", "LBSHIP-03", "LBPORT-02", "LBSHIP-05"],
            "replacement_paths": [
                "templates/library/web/",
                "shells/web/library/",
            ],
            "force_status": None,
            "retirement_action": "wait_for_spec010_prerequisites",
            "rationale": (
                "Legacy templates/web/ is replaced by templates/library/web/ for desktop "
                "Web (LBSHIP-03 Done); full retirement waits on mobile Web (LBPORT-02/LBSHIP-05)."
            ),
        }

    if rel_path.startswith("templates/native/"):
        return {
            "caller_domain": "template_legacy_native",
            "spec010_items": list(ALL_PLATFORM_GATE_ITEMS),
            "replacement_paths": [
                "templates/library/windows/",
                "templates/library/android/",
                "templates/library/ios/",
                "templates/library/host/",
            ],
            "force_status": None,
            "retirement_action": "wait_for_spec010_prerequisites",
            "rationale": (
                "Legacy templates/native/ static package template is superseded by "
                "templates/library/{windows,android,ios,host}/; removal waits on Android and iOS."
            ),
        }

    if rel_path.startswith("templates/windows/"):
        return {
            "caller_domain": "template_legacy_platform",
            "spec010_items": ["LBPORT-01", "LBSHIP-01"],
            "replacement_paths": ["templates/library/windows/"],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "retire_after_lbaudit_gate",
            "rationale": (
                "Legacy templates/windows/ is superseded by templates/library/windows/ (LBSHIP-01 Done)."
            ),
        }

    if rel_path.startswith("templates/"):
        return {
            "caller_domain": "template_legacy_platform",
            "spec010_items": list(ALL_PLATFORM_GATE_ITEMS),
            "replacement_paths": ["templates/library/"],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "wait_for_spec010_prerequisites",
            "rationale": (
                "Legacy platform template references old production entry points; retire "
                "after corresponding templates/library/ platform signs off."
            ),
        }

    # 5. Tools
    if rel_path.startswith("tools/project_builder/"):
        base_name = Path(rel_path).name
        if base_name in ("web_runtime.py", "test_runtime2d_builder.py"):
            return {
                "caller_domain": "tool_project_builder",
                "spec010_items": ["LBCOOK-02", "LBSHIP-03", "LBPORT-02", "LBSHIP-05"],
                "replacement_paths": [
                    "tools/project_builder/nova_builder/platform_web.py",
                    "tools/project_builder/nova_builder/library_export.py",
                ],
                "force_status": None,
                "retirement_action": "wait_for_spec010_prerequisites",
                "rationale": (
                    "Legacy Runtime2D Web/daScript builder path is superseded by "
                    "nova_builder/platform_web.py and library_export.py; retire after mobile Web closes."
                ),
            }
        if base_name in ("build_native.py", "test_build_native.py", "native_runtime.py"):
            return {
                "caller_domain": "tool_project_builder",
                "spec010_items": ["LBSHIP-01", "LBSHIP-02", "LBSHIP-04"],
                "replacement_paths": [
                    "tools/project_builder/nova_builder/platform_windows.py",
                    "tools/project_builder/nova_builder/platform_android.py",
                    "tools/project_builder/nova_builder/library_export.py",
                ],
                "force_status": None,
                "retirement_action": "wait_for_spec010_prerequisites",
                "rationale": (
                    "Legacy native_package / daScript Nano builder is superseded by per-platform "
                    "LIB builders; full removal waits on Android (LBSHIP-04) and iOS (LBSHIP-02)."
                ),
            }
        if base_name in ("sdk_pack.py", "test_sdk_pack.py"):
            return {
                "caller_domain": "tool_project_builder",
                "spec010_items": ["LBTYPE-02", "LBCOOK-03"],
                "replacement_paths": [
                    "tools/project_builder/nova_builder/library_distribution.py",
                    "tools/project_builder/nova_builder/library_artifact.py",
                ],
                "force_status": None,
                "retirement_action": "retire_after_lbaudit_gate",
                "rationale": (
                    "Legacy sdk_pack packaging of runtime_2d/templates/web is replaced by "
                    "SPEC-010 distribution packaging (LBTYPE-02, LBCOOK-03 Done)."
                ),
            }
        return {
            "caller_domain": "tool_project_builder",
            "spec010_items": ["LBCOOK-01", "LBCOOK-02", "LBCOOK-03"] + list(ALL_PLATFORM_GATE_ITEMS),
            "replacement_paths": [
                "tools/project_builder/nova_builder/library_project.py",
                "tools/project_builder/nova_builder/library_export.py",
                "tools/project_builder/nova_builder/library_template.py",
            ],
            "force_status": None,
            "needs_relocation": "engine/runtime_2d/shaders/" in sub_targets,
            "retirement_action": (
                "decouple_or_relocate_before_retirement"
                if "engine/runtime_2d/shaders/" in sub_targets
                else "wait_for_spec010_prerequisites"
            ),
            "rationale": (
                "Project builder module still references legacy Runtime2D/daScript/template "
                "paths; decouple after all SPEC-010 platform builders close."
            ),
        }

    if rel_path.startswith("tools/binding_generator/"):
        return {
            "caller_domain": "tool_binding_generator",
            "spec010_items": ["LBTYPE-01", "LBTYPE-02", "LBLANG-01"],
            "replacement_paths": [
                "tools/binding_generator/generate.py",
                "engine/reflection/public/",
            ],
            "force_status": None,
            "needs_relocation": bool(sub_targets),
            "retirement_action": (
                "decouple_or_relocate_before_retirement"
                if sub_targets
                else "retire_after_lbaudit_gate"
            ),
            "rationale": (
                "Binding generator presentation_ops references legacy engine/runtime_2d/ "
                "and templates/web/ contracts; decouple or retire during LBAUDIT-02."
            ),
        }

    if rel_path.startswith("tools/shader_compiler/"):
        return {
            "caller_domain": "tool_shader_compiler",
            "spec010_items": ["LBRES-01", "LBAUDIT-02"],
            "replacement_paths": ["engine/rendering/library/"],
            "force_status": None,
            "needs_relocation": True,
            "retirement_action": "decouple_or_relocate_before_retirement",
            "rationale": (
                "Shader compiler references builtin shader manifests under engine/runtime_2d/shaders/; "
                "relocate shared builtin shader definitions before removing engine/runtime_2d/."
            ),
        }

    if rel_path.startswith("tools/"):
        return {
            "caller_domain": "tool_other",
            "spec010_items": ["LBCOOK-01", "LBAUDIT-02"],
            "replacement_paths": ["tools/project_builder/nova_builder/library_project.py"],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "decouple_or_relocate_before_retirement",
            "rationale": "Legacy tool reference must be decoupled before removing legacy entry points.",
        }

    # 6. Engine directories
    if rel_path.startswith("engine/runtime_2d/presentation/"):
        return {
            "caller_domain": "engine_legacy_runtime_2d",
            "spec010_items": ["LBWORLD-03", "LBRES-01", "LBAUDIT-02"],
            "replacement_paths": ["engine/presentation/"],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "needs_relocation": True,
            "retirement_action": "retain_historical_evidence" if is_doc else "decouple_or_relocate_before_retirement",
            "rationale": (
                "Presentation common-subset library currently lives inside engine/runtime_2d/presentation/ "
                "and is wired unconditionally by root CMakeLists.txt; relocate before deleting engine/runtime_2d/."
            ),
        }

    if rel_path.startswith("engine/runtime_2d/"):
        return {
            "caller_domain": "engine_legacy_runtime_2d",
            "spec010_items": ["LBBASE-01", "LBFRAME-01", "LBWORLD-01"] + list(ALL_PLATFORM_GATE_ITEMS),
            "replacement_paths": [
                "engine/library/",
                "engine/scene/library/",
                "engine/rendering/library/",
            ],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "wait_for_spec010_prerequisites",
            "rationale": (
                "Legacy Runtime2D implementation/internal file; retired as a unit during LBAUDIT-02 "
                "once all four LIB platforms close and shared presentation/shader sub-trees are relocated."
            ),
        }

    if rel_path.startswith("engine/modules/dascript/"):
        return {
            "caller_domain": "engine_legacy_dascript",
            "spec010_items": ["LBLANG-01", "LBLANG-02", "LBLANG-03"] + list(ALL_PLATFORM_GATE_ITEMS),
            "replacement_paths": [
                "engine/scripting/language/",
                "engine/modules/coreclr/",
                "engine/modules/managed/",
                "sdk/csharp/",
            ],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "wait_for_spec010_prerequisites",
            "rationale": (
                "Legacy daScript module is superseded by SPEC-010 C-ABI + C# CoreCLR/managed path; "
                "retire as a unit once multi-platform managed verification (TASK-010-07/13) closes."
            ),
        }

    if rel_path.startswith("engine/ai_probe/"):
        return {
            "caller_domain": "engine_ai_probe",
            "spec010_items": ["LBDEV-01", "LBDEV-02", "LBTRACE-01", "LBTRACE-02"],
            "replacement_paths": [
                "engine/bridges/dev_session/",
                "engine/bridges/trace/",
                "tools/qa_cli/",
            ],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "retire_after_lbaudit_gate",
            "rationale": (
                "Legacy nova_vm_probe daScript link wiring in engine/ai_probe/CMakeLists.txt "
                "is superseded by SPEC-010 dev_session and trace bridges (LBDEV/LBTRACE Done)."
            ),
        }

    if rel_path.startswith("engine/"):
        return {
            "caller_domain": "engine_other",
            "spec010_items": ["LBBASE-01", "LBRES-01", "LBAUDIT-02"],
            "replacement_paths": ["engine/library/", "engine/rendering/library/"],
            "force_status": "historical_baseline_retain" if is_doc else None,
            "retirement_action": "retain_historical_evidence" if is_doc else "retire_after_lbaudit_gate",
            "rationale": (
                "Non-LIB engine module/verifier references legacy entry point; decouple or retire in LBAUDIT-02."
            ),
        }

    # 7. Tests
    if is_doc:
        return {
            "caller_domain": "test_evidence_doc",
            "spec010_items": ["LBAUDIT-02"],
            "replacement_paths": ["specs/010-library/evidence/"],
            "force_status": "historical_baseline_retain",
            "retirement_action": "retain_historical_evidence",
            "rationale": (
                "Historical test documentation/evidence retained per SPEC-010 research.md "
                "and FR-010-14 without erasing prior failure records."
            ),
        }

    if rel_path.startswith("tests/final-review/"):
        return {
            "caller_domain": "test_final_review",
            "spec010_items": ["LBAUDIT-01", "LBAUDIT-02"],
            "replacement_paths": ["tests/final-review/verify.py"],
            "force_status": "historical_baseline_retain",
            "retirement_action": "retain_historical_evidence",
            "rationale": (
                "Final-review suite ledger tracks both legacy historical baselines and SPEC-010 "
                "verifiers; update suite classification explicitly during LBAUDIT-02."
            ),
        }

    if rel_path.startswith("tests/c41_swap/"):
        return {
            "caller_domain": "test_legacy_historical",
            "spec010_items": ["LBAUDIT-02"],
            "replacement_paths": ["tests/library/resources/"],
            "force_status": "historical_baseline_retain",
            "retirement_action": "retain_historical_evidence",
            "rationale": (
                "Sealed historical C41 swap regression verifier retained for baseline comparison."
            ),
        }

    if rel_path.startswith((
        "tests/dascript_aot/",
        "tests/reload_dascript/",
        "tests/stress_hot_reload/",
        "tests/e2e_script_ui/",
        "tests/wire07_generated_bindings/",
        "tests/blind/",
        "tests/harden_ai_probe/",
        "tests/runtime/",
    )):
        return {
            "caller_domain": "test_legacy_dascript",
            "spec010_items": ["LBLANG-01", "LBLANG-02", "LBLANG-03", "LBDEV-01", "LBDEV-02"],
            "replacement_paths": [
                "tests/library/language/",
                "tests/library/session/",
                "tests/library/metadata/",
            ],
            "force_status": None,
            "retirement_action": "migrate_or_archive_test_suite",
            "rationale": (
                "Legacy daScript/reload/probe test suite is superseded by tests/library/{language,session,metadata}/; "
                "preserve failure vectors and archive/retire during LBAUDIT-02."
            ),
        }

    if rel_path.startswith(("tests/web_host/", "tests/wasm_budget_2d/")):
        return {
            "caller_domain": "test_legacy_web_host",
            "spec010_items": ["LBSHIP-03", "LBPORT-02", "LBSHIP-05"],
            "replacement_paths": [
                "tests/library/platform/web/",
                "tests/library/platform/mobile_web/",
            ],
            "force_status": None,
            "retirement_action": "wait_for_spec010_prerequisites",
            "rationale": (
                "Legacy Runtime2D Web host/budget suite is replaced by tests/library/platform/web/ "
                "(LBSHIP-03 Done) and mobile_web/ (LBSHIP-05 Planned)."
            ),
        }

    if rel_path.startswith("tests/presentation/"):
        return {
            "caller_domain": "test_legacy_presentation",
            "spec010_items": ["LBWORLD-03", "LBTRACE-01", "LBAUDIT-02"],
            "replacement_paths": [
                "tests/library/world/",
                "tests/library/trace/",
            ],
            "force_status": None,
            "needs_relocation": bool(sub_targets),
            "retirement_action": (
                "decouple_or_relocate_before_retirement"
                if sub_targets
                else "migrate_or_archive_test_suite"
            ),
            "rationale": (
                "Presentation test suite depends on engine/runtime_2d/ (and/or presentation sub-libs); "
                "relocate shared presentation libraries or migrate tests before removing engine/runtime_2d/."
            ),
        }

    if rel_path.startswith("tests/android/"):
        return {
            "caller_domain": "test_legacy_platform",
            "spec010_items": ["LBPORT-04", "LBSHIP-04"],
            "replacement_paths": ["tests/library/platform/android/"],
            "force_status": None,
            "retirement_action": "wait_for_spec010_prerequisites",
            "rationale": (
                "Legacy Android game test waits for LBPORT-04 and LBSHIP-04 physical device sign-off."
            ),
        }

    if rel_path.startswith("tests/rhi_d3d12/"):
        return {
            "caller_domain": "test_legacy_platform",
            "spec010_items": ["LBPORT-01", "LBSHIP-01"],
            "replacement_paths": ["tests/library/platform/windows/"],
            "force_status": None,
            "retirement_action": "migrate_or_archive_test_suite",
            "rationale": (
                "Windows D3D12 LIB replacement (LBSHIP-01) is Done; decouple legacy "
                "NOVA_NATIVE_PACKAGE_DIR / engine/runtime_2d/ references during LBAUDIT-02."
            ),
        }

    return {
        "caller_domain": "test_legacy_other",
        "spec010_items": ["LBBASE-01", "LBFRAME-01", "LBRES-01", "LBAUDIT-02"],
        "replacement_paths": [
            "tests/library/embed/",
            "tests/library/frame/",
            "tests/library/resources/",
        ],
        "force_status": None,
        "retirement_action": "migrate_or_archive_test_suite",
        "rationale": (
            "Legacy test suite references old production entry points; preserve negative "
            "regression inputs and migrate or retire during LBAUDIT-02."
        ),
    }


def _evaluate_replacement_status(
    repo_root: Path,
    mapping: dict[str, Any],
    work_statuses: dict[str, str],
) -> dict[str, Any]:
    """Compute replacement_status, on-disk path presence, and blocking SPEC-010 items."""
    spec010_items: list[str] = list(dict.fromkeys(mapping["spec010_items"]))
    replacement_paths: list[str] = list(dict.fromkeys(mapping["replacement_paths"]))

    present_paths: list[str] = []
    missing_paths: list[str] = []
    for rel in replacement_paths:
        norm = rel.rstrip("/")
        candidate = repo_root / norm
        if candidate.exists() and not _is_symlink_or_reparse(candidate):
            present_paths.append(rel)
        else:
            missing_paths.append(rel)

    # Items other than LBAUDIT-01/02 are functional prerequisites for retiring callers.
    prereq_items = [item for item in spec010_items if not item.startswith("LBAUDIT-")]
    blocking_items = [
        f"{item}:{work_statuses.get(item, 'Unknown')}"
        for item in prereq_items
        if work_statuses.get(item, "Unknown") != "Done"
    ]
    done_prereqs = [
        item for item in prereq_items if work_statuses.get(item, "Unknown") == "Done"
    ]

    forced = mapping.get("force_status")
    needs_relocation = bool(mapping.get("needs_relocation", False))

    if forced is not None:
        status = forced
    elif needs_relocation and (missing_paths or blocking_items or not prereq_items):
        status = "replacement_in_progress" if (present_paths or done_prereqs) else "replacement_missing"
    elif needs_relocation:
        # Shared sub-trees under engine/runtime_2d/{presentation,shaders}/ still must be
        # relocated even if functional LIB items are Done.
        status = "replacement_in_progress"
    elif not blocking_items and not missing_paths:
        status = "replaced_ready_to_retire"
    elif present_paths or done_prereqs:
        status = "replacement_in_progress"
    else:
        status = "replacement_missing"

    return {
        "replacement_status": status,
        "spec010_items": spec010_items,
        "blocking_spec010_items": (
            [] if status == "historical_baseline_retain" else sorted(blocking_items)
        ),
        "replacement_paths": replacement_paths,
        "replacement_paths_present": sorted(present_paths),
        "replacement_paths_missing": sorted(missing_paths),
        "needs_subpath_relocation": needs_relocation,
    }


def scan_repository(
    repo_root: Path,
    *,
    scan_roots: tuple[str, ...] = DEFAULT_SCAN_ROOTS,
    exclude_prefixes: tuple[str, ...] = DEFAULT_EXCLUDED_PREFIXES,
    include_self_internal: bool = True,
) -> dict[str, Any]:
    """Scan repo_root (read-only) and build the deterministic legacy caller checklist."""
    root = Path(repo_root).resolve()
    if not root.exists() or not root.is_dir():
        raise InventoryError(f"repository root does not exist or is not a directory: {repo_root}")

    work_statuses, work_source = load_spec010_work_statuses(root)
    candidates, skipped_symlinks, missing_roots = _iter_scan_files(
        root, scan_roots, exclude_prefixes
    )

    scanned_text_files = 0
    skipped_binary_files = 0
    all_callers: list[dict[str, Any]] = []

    for rel_path, file_path in candidates:
        raw = file_path.read_bytes()
        if _is_probably_binary(file_path, raw):
            skipped_binary_files += 1
            continue
        scanned_text_files += 1
        text = raw.decode("utf-8", errors="replace")
        extracted = _extract_matches(rel_path, text)
        if not extracted["legacy_entries"]:
            continue

        owner_entry = _owning_legacy_entry(rel_path)
        if owner_entry is None:
            caller_scope = "external_caller"
        elif any(e != owner_entry for e in extracted["legacy_entries"]):
            caller_scope = "cross_legacy"
        else:
            caller_scope = "self_internal"

        mapping = _classify_domain_and_mapping(
            rel_path,
            extracted["legacy_entries"],
            extracted["sub_targets"],
            caller_scope,
        )
        evaluation = _evaluate_replacement_status(root, mapping, work_statuses)

        all_callers.append({
            "path": rel_path,
            "caller_scope": caller_scope,
            "caller_domain": mapping["caller_domain"],
            "legacy_entries": extracted["legacy_entries"],
            "sub_targets": extracted["sub_targets"],
            "reference_kinds": extracted["reference_kinds"],
            "rule_ids": extracted["rule_ids"],
            "matched_line_count": extracted["matched_line_count"],
            "sample_matches": extracted["sample_matches"],
            "replacement_status": evaluation["replacement_status"],
            "retirement_action": mapping["retirement_action"],
            "spec010_items": evaluation["spec010_items"],
            "blocking_spec010_items": evaluation["blocking_spec010_items"],
            "replacement_paths": evaluation["replacement_paths"],
            "replacement_paths_present": evaluation["replacement_paths_present"],
            "replacement_paths_missing": evaluation["replacement_paths_missing"],
            "needs_subpath_relocation": evaluation["needs_subpath_relocation"],
            "rationale": mapping["rationale"],
        })

    all_callers.sort(key=lambda row: row["path"])

    # Compute per-entry-point summary over ALL discovered callers before optional filtering.
    global_gate_blockers = sorted(
        f"{item}:{work_statuses.get(item, 'Unknown')}"
        for item in (*ALL_PLATFORM_GATE_ITEMS, "LBAUDIT-01", "LBAUDIT-02")
        if work_statuses.get(item, "Unknown") != "Done"
    )

    entry_summaries: list[dict[str, Any]] = []
    for entry in LEGACY_ENTRY_POINTS:
        entry_dir = root / entry.rstrip("/")
        exists_on_disk = entry_dir.exists() and not _is_symlink_or_reparse(entry_dir)
        referencing = [c for c in all_callers if entry in c["legacy_entries"]]
        external = [c for c in referencing if c["caller_scope"] == "external_caller"]
        cross_legacy = [c for c in referencing if c["caller_scope"] == "cross_legacy"]
        self_internal = [c for c in referencing if c["caller_scope"] == "self_internal"]

        ext_status_counts: dict[str, int] = {}
        entry_blockers: set[str] = set()
        needs_relocation_files: list[str] = []
        for caller in external:
            st = caller["replacement_status"]
            ext_status_counts[st] = ext_status_counts.get(st, 0) + 1
            entry_blockers.update(caller["blocking_spec010_items"])
            if caller["needs_subpath_relocation"]:
                needs_relocation_files.append(caller["path"])

        lib_leaks = ext_status_counts.get("violation_lib_leak", 0)
        non_ready_external = sum(
            count
            for st, count in ext_status_counts.items()
            if st not in ("replaced_ready_to_retire", "historical_baseline_retain")
        )
        can_retire_now = (
            lib_leaks == 0
            and non_ready_external == 0
            and not entry_blockers
            and not global_gate_blockers
        )

        if can_retire_now:
            gate_summary = "Ready to retire (all prerequisites Done and zero blocking external callers)."
        else:
            reasons: list[str] = []
            if lib_leaks:
                reasons.append(f"{lib_leaks} SPEC-010 LIB leak violation(s)")
            if non_ready_external:
                reasons.append(f"{non_ready_external} non-ready external caller(s)")
            if needs_relocation_files:
                reasons.append(
                    f"{len(needs_relocation_files)} caller(s) requiring presentation/shader subpath relocation"
                )
            if entry_blockers:
                reasons.append("incomplete SPEC-010 items: " + ", ".join(sorted(entry_blockers)))
            elif global_gate_blockers:
                reasons.append("LBAUDIT-02 gate open: " + ", ".join(global_gate_blockers))
            gate_summary = "Blocked: " + "; ".join(reasons) + "."

        entry_summaries.append({
            "entry_point": entry,
            "exists_on_disk": exists_on_disk,
            "external_caller_count": len(external),
            "cross_legacy_caller_count": len(cross_legacy),
            "self_internal_file_count": len(self_internal),
            "total_reference_lines": sum(c["matched_line_count"] for c in referencing),
            "external_status_counts": dict(sorted(ext_status_counts.items())),
            "blocking_spec010_items": sorted(entry_blockers),
            "relocation_required_caller_count": len(needs_relocation_files),
            "can_retire_now": can_retire_now,
            "retirement_gate_summary": gate_summary,
        })

    scope_counts: dict[str, int] = {}
    status_counts: dict[str, int] = {}
    external_status_counts: dict[str, int] = {}
    domain_counts: dict[str, int] = {}
    lib_leak_paths: list[str] = []

    for caller in all_callers:
        scope = caller["caller_scope"]
        status = caller["replacement_status"]
        domain = caller["caller_domain"]
        scope_counts[scope] = scope_counts.get(scope, 0) + 1
        status_counts[status] = status_counts.get(status, 0) + 1
        domain_counts[domain] = domain_counts.get(domain, 0) + 1
        if scope == "external_caller":
            external_status_counts[status] = external_status_counts.get(status, 0) + 1
        if status == "violation_lib_leak":
            lib_leak_paths.append(caller["path"])

    emitted_callers = (
        all_callers
        if include_self_internal
        else [c for c in all_callers if c["caller_scope"] != "self_internal"]
    )

    payload: dict[str, Any] = {
        "schema": SCHEMA_VERSION,
        "scan_roots": list(scan_roots),
        "excluded_prefixes": list(exclude_prefixes),
        "legacy_entry_points_monitored": list(LEGACY_ENTRY_POINTS),
        "work_status_source": work_source,
        "include_self_internal": include_self_internal,
        "summary": {
            "scanned_text_files": scanned_text_files,
            "skipped_binary_files": skipped_binary_files,
            "skipped_symlinks": skipped_symlinks,
            "missing_scan_roots": missing_roots,
            "total_matched_files": len(all_callers),
            "emitted_caller_rows": len(emitted_callers),
            "scope_counts": dict(sorted(scope_counts.items())),
            "status_counts": dict(sorted(status_counts.items())),
            "external_status_counts": dict(sorted(external_status_counts.items())),
            "domain_counts": dict(sorted(domain_counts.items())),
            "lib_leak_count": len(lib_leak_paths),
            "lib_leak_paths": sorted(lib_leak_paths),
            "global_lbaudit_gate_blockers": global_gate_blockers,
            "all_legacy_entries_ready_to_retire": all(
                row["can_retire_now"] for row in entry_summaries
            ),
        },
        "legacy_entry_points": entry_summaries,
        "callers": emitted_callers,
    }

    canonical_bytes = json.dumps(
        payload, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")
    payload["checklist_sha256"] = hashlib.sha256(canonical_bytes).hexdigest()
    return payload


def format_json(report: dict[str, Any]) -> str:
    """Serialize report to canonical deterministic UTF-8 JSON."""
    return json.dumps(report, indent=2, sort_keys=True, ensure_ascii=False) + "\n"


def _md_escape(value: str) -> str:
    return value.replace("|", "\\|").replace("\n", " ")


def format_markdown(report: dict[str, Any]) -> str:
    """Render report as a deterministic Markdown LBAUDIT-02 retirement checklist."""
    summary = report["summary"]
    lines: list[str] = [
        "# SPEC-010 LBAUDIT-02 Legacy Caller Retirement Checklist",
        "",
        f"- **Schema**: `{report['schema']}`",
        f"- **Checklist SHA-256**: `{report['checklist_sha256']}`",
        f"- **Work Status Source**: `{report['work_status_source']}`",
        f"- **Scan Roots**: {', '.join(f'`{r}`' for r in report['scan_roots'])}",
        f"- **Excluded Prefixes**: {', '.join(f'`{p}`' for p in report['excluded_prefixes']) or '(none)'}",
        f"- **Scanned Text Files**: {summary['scanned_text_files']} "
        f"(skipped binary: {summary['skipped_binary_files']}, symlinks: {len(summary['skipped_symlinks'])})",
        f"- **Matched Files**: {summary['total_matched_files']} "
        f"(external: {summary['scope_counts'].get('external_caller', 0)}, "
        f"cross-legacy: {summary['scope_counts'].get('cross_legacy', 0)}, "
        f"self-internal: {summary['scope_counts'].get('self_internal', 0)})",
        f"- **SPEC-010 LIB Surface Leaks**: {summary['lib_leak_count']}",
        "",
        "## 1. Legacy Entry-Point Retirement Gate Summary",
        "",
        "| Legacy Entry Point | On Disk | External Callers | Cross-Legacy | Self-Internal | Blocking SPEC-010 Items | Can Retire Now | Gate Summary |",
        "| --- | --- | ---: | ---: | ---: | --- | --- | --- |",
    ]

    for row in report["legacy_entry_points"]:
        blockers = ", ".join(row["blocking_spec010_items"]) if row["blocking_spec010_items"] else "-"
        lines.append(
            f"| `{row['entry_point']}` | {'yes' if row['exists_on_disk'] else 'no'} | "
            f"{row['external_caller_count']} | {row['cross_legacy_caller_count']} | "
            f"{row['self_internal_file_count']} | {_md_escape(blockers)} | "
            f"{'YES' if row['can_retire_now'] else 'NO'} | {_md_escape(row['retirement_gate_summary'])} |"
        )

    lines.extend([
        "",
        "## 2. External Caller Status Breakdown",
        "",
        "| Replacement Status | External Callers |",
        "| --- | ---: |",
    ])
    for status, count in sorted(summary["external_status_counts"].items()):
        lines.append(f"| `{status}` | {count} |")
    if not summary["external_status_counts"]:
        lines.append("| `(none)` | 0 |")

    external_callers = [
        c for c in report["callers"] if c["caller_scope"] == "external_caller"
    ]
    lines.extend([
        "",
        f"## 3. External Callers Retirement Checklist ({len(external_callers)})",
        "",
    ])

    if not external_callers:
        lines.append("- [x] No external callers reference monitored legacy entry points.")
    else:
        by_domain: dict[str, list[dict[str, Any]]] = {}
        for caller in external_callers:
            by_domain.setdefault(caller["caller_domain"], []).append(caller)

        for domain in sorted(by_domain):
            rows = by_domain[domain]
            lines.extend([
                f"### `{domain}` ({len(rows)})",
                "",
            ])
            for caller in rows:
                checked = "x" if caller["replacement_status"] == "historical_baseline_retain" else " "
                entries = ", ".join(f"`{e}`" for e in caller["legacy_entries"])
                kinds = ", ".join(caller["reference_kinds"])
                sample_lines = ", ".join(f"L{m['line']}" for m in caller["sample_matches"][:5])
                if caller["matched_line_count"] > 5:
                    sample_lines += f" (+{caller['matched_line_count'] - 5} more)"
                repl_str = ", ".join(f"`{p}`" for p in caller["replacement_paths"]) or "(none)"
                blockers = (
                    "; blockers: " + ", ".join(caller["blocking_spec010_items"])
                    if caller["blocking_spec010_items"]
                    else ""
                )
                reloc = "; subpath relocation required" if caller["needs_subpath_relocation"] else ""
                lines.append(
                    f"- [{checked}] `{caller['path']}` -- refs: {entries} ({kinds}; {sample_lines}) | "
                    f"status: `{caller['replacement_status']}` | action: `{caller['retirement_action']}` | "
                    f"SPEC-010 replacement: {repl_str}{blockers}{reloc}"
                )
            lines.append("")

    cross_legacy = [
        c for c in report["callers"] if c["caller_scope"] == "cross_legacy"
    ]
    lines.extend([
        f"## 4. Cross-Legacy References ({len(cross_legacy)})",
        "",
    ])
    if not cross_legacy:
        lines.append("_None._")
    else:
        lines.extend([
            "| File | Legacy Entry Points Referenced | Replacement Status | Action |",
            "| --- | --- | --- | --- |",
        ])
        for caller in cross_legacy:
            entries = ", ".join(f"`{e}`" for e in caller["legacy_entries"])
            lines.append(
                f"| `{caller['path']}` | {entries} | `{caller['replacement_status']}` | `{caller['retirement_action']}` |"
            )

    self_internal = [
        c for c in report["callers"] if c["caller_scope"] == "self_internal"
    ]
    lines.extend([
        "",
        f"## 5. Self-Internal Legacy Files ({len(self_internal)})",
        "",
    ])
    if not report["include_self_internal"]:
        lines.append("_Omitted by `--external-only`; see entry-point counts in Section 1._")
    elif not self_internal:
        lines.append("_None._")
    else:
        for caller in self_internal:
            lines.append(
                f"- `{caller['path']}` ({caller['matched_line_count']} matched line(s), "
                f"status: `{caller['replacement_status']}`)"
            )

    lines.append("")
    return "\n".join(lines)


def default_repo_root() -> Path:
    """Resolve NovaEngine repo root relative to tests/library/audit/inventory_legacy_callers.py."""
    return Path(__file__).resolve().parents[3]


def _write_output(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Read-only SPEC-010 LBAUDIT-02 legacy production caller inventory tool. "
            "Scans CMakeLists.txt, shells/, templates/, tools/, tests/, and engine/ "
            "and emits a deterministic JSON/Markdown retirement checklist."
        )
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=default_repo_root(),
        help="Repository root directory to scan (default: auto-detected NovaEngine root).",
    )
    parser.add_argument(
        "--format",
        choices=("json", "markdown", "summary"),
        default="json",
        help="Format printed to stdout when --json-out/--markdown-out are not exclusive (default: json).",
    )
    parser.add_argument(
        "--json-out",
        type=Path,
        default=None,
        help="Optional output path to write the deterministic JSON checklist.",
    )
    parser.add_argument(
        "--markdown-out",
        type=Path,
        default=None,
        help="Optional output path to write the deterministic Markdown checklist.",
    )
    parser.add_argument(
        "--external-only",
        action="store_true",
        help="Omit self_internal legacy files from the callers list (summary counts remain complete).",
    )
    parser.add_argument(
        "--no-fail-on-lib-leak",
        action="store_true",
        help="Do not exit non-zero when a SPEC-010 LIB directory references a legacy entry point.",
    )
    parser.add_argument(
        "--fail-if-unretired",
        action="store_true",
        help="Exit with status 3 if any non-historical external caller remains (post-LBAUDIT-02 gate).",
    )
    return parser


def main(argv: list[str] | None = None) -> int:
    if hasattr(sys.stdout, "reconfigure"):
        try:
            sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass
    parser = build_arg_parser()
    args = parser.parse_args(argv)

    try:
        report = scan_repository(
            args.repo_root,
            include_self_internal=not args.external_only,
        )
    except InventoryError as exc:
        print(f"inventory_legacy_callers: error: {exc}", file=sys.stderr)
        return 1

    json_text = format_json(report)
    md_text = format_markdown(report)

    if args.json_out is not None:
        _write_output(args.json_out, json_text)
    if args.markdown_out is not None:
        _write_output(args.markdown_out, md_text)

    if args.format == "json":
        sys.stdout.write(json_text)
    elif args.format == "markdown":
        sys.stdout.write(md_text)
    else:
        summary = report["summary"]
        sys.stdout.write(
            f"schema={report['schema']} sha256={report['checklist_sha256'][:16]} "
            f"scanned={summary['scanned_text_files']} matched={summary['total_matched_files']} "
            f"external={summary['scope_counts'].get('external_caller', 0)} "
            f"cross_legacy={summary['scope_counts'].get('cross_legacy', 0)} "
            f"self_internal={summary['scope_counts'].get('self_internal', 0)} "
            f"lib_leaks={summary['lib_leak_count']}\n"
        )

    if not args.no_fail_on_lib_leak and report["summary"]["lib_leak_count"] > 0:
        return 2

    if args.fail_if_unretired:
        unretired = [
            c
            for c in report["callers"]
            if c["caller_scope"] == "external_caller"
            and c["replacement_status"] != "historical_baseline_retain"
        ]
        if unretired:
            return 3

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
