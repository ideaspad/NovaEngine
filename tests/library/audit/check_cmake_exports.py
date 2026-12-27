"""SPEC-010 LIB CMake target export, dependency DAG, and legacy-isolation auditor.

Pure-Python 3.11+ static scanner (stdlib only) auditing all Nova* LIB CMake
packages and their corresponding Nova*Config.cmake.in templates:

  1. cmake/library/CMakeLists.txt              (NovaRuntime -> Nova::Runtime)
  2. engine/extension/package/CMakeLists.txt   (NovaModules -> Nova::Modules, Nova::Services)
  3. engine/reflection/package/CMakeLists.txt  (NovaMetadata -> Nova::Metadata)
  4. engine/scene/library/CMakeLists.txt       (NovaWorld -> Nova::World)
  5. engine/asset/library/CMakeLists.txt       (NovaResources -> Nova::Resources, Nova::WorldResources)
  6. engine/rendering/library/CMakeLists.txt   (NovaGraphics -> Nova::Graphics)
  7. engine/scripting/language/CMakeLists.txt  (NovaLanguage -> Nova::Language)
  8. engine/modules/coreclr/CMakeLists.txt     (NovaCoreClr -> Nova::CoreClr)
  9. engine/bridges/trace/CMakeLists.txt       (NovaTrace -> Nova::Trace [dev-only])

Enforces:
  - Strict acyclic dependency DAG (target-level Nova::* and package-level Nova*)
    with zero upward or unauthorized cross-layer dependencies (docs/architecture.md §5).
  - Strict dev-only isolation: shipping packages must never depend on NovaTrace,
    and NovaTrace must fail closed under NOVA_SHIPPING.
  - Zero unauthorized links, includes, or source paths referencing legacy targets
    (runtime_2d, dascript, rmlui, spine_2d, ui_presentation, nova_ui, nova_vfx,
    nova_ai_probe, etc.).
  - Valid CMake package & export conventions: cmake_minimum_required >= 3.23,
    project(Nova* VERSION ... LANGUAGES CXX), matching Nova:: ALIAS & EXPORT_NAME,
    install(TARGETS ... EXPORT ...) paired with install(EXPORT ... NAMESPACE Nova::),
    configure_package_config_file + write_basic_package_version_file(ExactVersion),
    Nova*Config.cmake.in hygiene (@PACKAGE_INIT@, check_required_components,
    *Targets.cmake inclusion, duplicate-target origin guard, upstream dependency
    re-declaration), static C++20 / no-RTTI / no-exceptions flags, and absence of
    hardcoded local workspace paths or BUILD_INTERFACE leaks.
"""
from __future__ import annotations

import argparse
from collections.abc import Iterable, Sequence
from dataclasses import asdict, dataclass
from graphlib import CycleError, TopologicalSorter
import json
from pathlib import Path
import re
import stat
import sys

sys.dont_write_bytecode = True

SCHEMA_VERSION = "nova.library.audit.cmake_exports.v1"

CANONICAL_LIB_PACKAGES: tuple[str, ...] = (
    "cmake/library/CMakeLists.txt",
    "engine/extension/package/CMakeLists.txt",
    "engine/reflection/package/CMakeLists.txt",
    "engine/scene/library/CMakeLists.txt",
    "engine/asset/library/CMakeLists.txt",
    "engine/rendering/library/CMakeLists.txt",
    "engine/scripting/language/CMakeLists.txt",
    "engine/modules/coreclr/CMakeLists.txt",
    "engine/bridges/trace/CMakeLists.txt",
)

# Strict architectural layers per docs/architecture.md §5.1 and ADR-0033.
# Dependencies may only flow strictly downward (or to explicitly authorized
# peer/external interfaces in ALLOWED_TARGET_DEPS / ALLOWED_PACKAGE_DEPS).
TARGET_LAYERS: dict[str, int] = {
    "Nova::Runtime": 0,
    "Nova::Modules": 0,
    "Nova::Metadata": 0,
    "Nova::Services": 1,
    "Nova::World": 1,
    "Nova::Resources": 1,
    "Nova::WorldResources": 2,
    "Nova::Language": 2,
    "Nova::Graphics": 3,
    "Nova::CoreClr": 3,
    "Nova::Trace": 4,
}

PACKAGE_LAYERS: dict[str, int] = {
    "NovaRuntime": 0,
    "NovaModules": 0,
    "NovaMetadata": 0,
    "NovaWorld": 1,
    "NovaResources": 1,
    "NovaLanguage": 2,
    "NovaGraphics": 3,
    "NovaCoreClr": 3,
    "NovaTrace": 4,
}

# Explicit authorized direct target dependencies (Nova::* -> allowed Nova::*).
ALLOWED_TARGET_DEPS: dict[str, frozenset[str]] = {
    "Nova::Runtime": frozenset(),
    "Nova::Modules": frozenset(),
    "Nova::Metadata": frozenset(),
    "Nova::Services": frozenset({"Nova::Modules", "Nova::Runtime"}),
    "Nova::World": frozenset({"Nova::Runtime"}),
    "Nova::Resources": frozenset({"Nova::Runtime"}),
    "Nova::WorldResources": frozenset({"Nova::Resources", "Nova::World", "Nova::Runtime"}),
    "Nova::Language": frozenset({"Nova::Runtime", "Nova::Halo"}),
    "Nova::Graphics": frozenset({"Nova::WorldResources", "Nova::Resources", "Nova::World", "Nova::Runtime"}),
    "Nova::CoreClr": frozenset({"Nova::Language", "Nova::Runtime"}),
    "Nova::Trace": frozenset({"Nova::Graphics", "Nova::WorldResources", "Nova::Resources", "Nova::World", "Nova::Runtime"}),
}

# Explicit authorized direct package dependencies (find_package / find_dependency).
ALLOWED_PACKAGE_DEPS: dict[str, frozenset[str]] = {
    "NovaRuntime": frozenset(),
    "NovaModules": frozenset({"NovaRuntime"}),
    "NovaMetadata": frozenset({"NovaModules"}),
    "NovaWorld": frozenset({"NovaRuntime"}),
    "NovaResources": frozenset({"NovaRuntime", "NovaWorld"}),
    "NovaLanguage": frozenset({"NovaRuntime", "NovaHalo"}),
    "NovaGraphics": frozenset({"NovaResources"}),
    "NovaCoreClr": frozenset({"NovaLanguage"}),
    "NovaTrace": frozenset({"NovaGraphics"}),
}

# Project-provided external metadata package consumed by NovaLanguage.
EXTERNAL_NOVA_PACKAGES: frozenset[str] = frozenset({"NovaHalo"})
EXTERNAL_NOVA_TARGETS: frozenset[str] = frozenset({"Nova::Halo"})

DEV_ONLY_PACKAGES: frozenset[str] = frozenset({"NovaTrace"})
DEV_ONLY_TARGETS: frozenset[str] = frozenset({"Nova::Trace"})

# Legacy targets and packages that SPEC-010 LIB packages must never link or find.
FORBIDDEN_LEGACY_TARGETS: frozenset[str] = frozenset({
    "das_nano",
    "dascript",
    "libdascript",
    "nova::ai_probe",
    "nova::asset",
    "nova::dascript",
    "nova::diagnostics",
    "nova::editor",
    "nova::input",
    "nova::kernel",
    "nova::localization",
    "nova::packaging",
    "nova::probe",
    "nova::render_core",
    "nova::renderer_2d",
    "nova::rmlui",
    "nova::runtime2d",
    "nova::runtime_2d",
    "nova::scene",
    "nova::spine",
    "nova::spine_2d",
    "nova::ui",
    "nova::vfx",
    "nova_ai_probe",
    "nova_asset",
    "nova_dascript",
    "nova_diagnostics",
    "nova_editor",
    "nova_input",
    "nova_kernel",
    "nova_localization",
    "nova_packaging",
    "nova_probe",
    "nova_render_core",
    "nova_renderer_2d",
    "nova_rmlui",
    "nova_runtime_2d",
    "nova_scene",
    "nova_script_reload",
    "nova_spine",
    "nova_spine_2d",
    "nova_tests",
    "nova_ui",
    "nova_vfx",
    "nova_vfx_compute",
    "novaasset",
    "novadasnano",
    "novadiagnostics",
    "novainput",
    "novalocalization",
    "novapackaging",
    "novaprobe",
    "novaruntime2d",
    "novascriptreload",
    "novastaticrml",
    "novaui",
    "novavfx",
    "novavfxcompute",
    "rmlcore",
    "rmldebugger",
    "rmlui",
    "runtime_2d",
    "spine-cpp",
    "spine_2d",
    "spine_runtime",
})

FORBIDDEN_LEGACY_PATH_RE = re.compile(
    r"(?:^|[/\\])(?:"
    r"runtime_2d"
    r"|dascript"
    r"|rmlui"
    r"|spine_2d"
    r"|ui_presentation"
    r"|ai_probe"
    r"|renderer_2d"
    r"|novadasnano\.cmake"
    r"|novastaticrml\.cmake"
    r")(?=$|[/\\])"
    r"|(?:^|[/\\])engine[/\\](?:ui|vfx|kernel|packaging|diagnostics|localization|input)(?=$|[/\\])"
    r"|(?:^|[/\\])templates[/\\](?:web|native)(?=$|[/\\])"
    r"|(?:^|[/\\])third_party[/\\](?:rmlui|dascript|spine)(?=$|[/\\])",
    re.IGNORECASE,
)

ABSOLUTE_WORKSPACE_PATH_RE = re.compile(
    r"(?:[A-Za-z]:[/\\](?:NovaEngine|Users[/\\]|NovaRuns|Program Files|worktrees)"
    r"|/(?:Users|home)/[A-Za-z0-9_.-]+/)",
    re.IGNORECASE,
)

CMAKE_BUILTIN_MODULES: frozenset[str] = frozenset({
    "cmakedependentoption",
    "cmakefinddependencymacro",
    "cmakepackageconfighelpers",
    "cmakeprinthelpers",
    "checkcxxcompilerflag",
    "checkincludefile",
    "ctest",
    "fetchcontent",
    "gnuinstalldirs",
})

LINK_KEYWORDS: frozenset[str] = frozenset({
    "PUBLIC",
    "PRIVATE",
    "INTERFACE",
    "LINK_PUBLIC",
    "LINK_PRIVATE",
    "LINK_INTERFACE_LIBRARIES",
    "DEBUG",
    "OPTIMIZED",
    "GENERAL",
})

MIN_CMAKE_VERSION: tuple[int, int] = (3, 23)


@dataclass(frozen=True)
class CMakeCommand:
    name: str
    args: tuple[str, ...]
    line: int
    file: str


@dataclass(frozen=True)
class Finding:
    file: str
    line: int
    package: str
    category: str
    rule: str
    message: str
    evidence: str = ""

    def format(self) -> str:
        suffix = f" ({self.evidence})" if self.evidence else ""
        return f"{self.file}:{self.line}: [{self.category}/{self.rule}] {self.package}: {self.message}{suffix}"

    def to_dict(self) -> dict[str, object]:
        return asdict(self)


@dataclass(frozen=True)
class TargetInfo:
    cmake_name: str
    export_name: str
    qualified_name: str
    kind: str
    export_set: str
    package: str
    file: str
    line: int
    linked_nova_targets: tuple[str, ...]
    linked_all_targets: tuple[str, ...]

    def to_dict(self) -> dict[str, object]:
        return asdict(self)


@dataclass(frozen=True)
class PackageInfo:
    name: str
    version: str
    cmake_file: str
    config_template: str | None
    dev_only: bool
    targets: tuple[TargetInfo, ...]
    export_sets: dict[str, dict[str, str]]
    cmake_find_packages: tuple[str, ...]
    config_find_packages: tuple[str, ...]
    config_included_exports: tuple[str, ...]

    def to_dict(self) -> dict[str, object]:
        return {
            "name": self.name,
            "version": self.version,
            "cmake_file": self.cmake_file,
            "config_template": self.config_template,
            "dev_only": self.dev_only,
            "targets": [t.to_dict() for t in self.targets],
            "export_sets": dict(sorted(self.export_sets.items())),
            "cmake_find_packages": list(self.cmake_find_packages),
            "config_find_packages": list(self.config_find_packages),
            "config_included_exports": list(self.config_included_exports),
        }


@dataclass(frozen=True)
class AuditReport:
    schema: str
    repo_root: str
    packages: tuple[PackageInfo, ...]
    target_dag: dict[str, list[str]]
    package_dag: dict[str, list[str]]
    topological_target_order: tuple[str, ...]
    topological_package_order: tuple[str, ...]
    findings: tuple[Finding, ...]

    @property
    def passed(self) -> bool:
        return not self.findings

    def to_dict(self) -> dict[str, object]:
        return {
            "schema": self.schema,
            "passed": self.passed,
            "repo_root": self.repo_root,
            "package_count": len(self.packages),
            "target_count": sum(len(p.targets) for p in self.packages),
            "finding_count": len(self.findings),
            "packages": [p.to_dict() for p in self.packages],
            "target_dag": dict(sorted(self.target_dag.items())),
            "package_dag": dict(sorted(self.package_dag.items())),
            "topological_target_order": list(self.topological_target_order),
            "topological_package_order": list(self.topological_package_order),
            "findings": [f.to_dict() for f in self.findings],
        }

    def to_text(self, *, verbose: bool = False) -> str:
        lines: list[str] = []
        if verbose:
            lines.append("LIB CMake packages audited:")
            for pkg in self.packages:
                tgts = ", ".join(t.qualified_name for t in pkg.targets) or "(none)"
                lines.append(
                    f"  {pkg.name} ({pkg.version}) [{pkg.cmake_file}] -> targets: {tgts}"
                )
            lines.append("Target DAG (consumer -> direct Nova::* dependencies):")
            for tgt, deps in sorted(self.target_dag.items()):
                dep_str = ", ".join(deps) if deps else "(none)"
                lines.append(f"  {tgt} -> {dep_str}")
            if self.topological_target_order:
                lines.append(
                    "Topological target order (base -> leaf): "
                    + " -> ".join(self.topological_target_order)
                )
        for finding in self.findings:
            lines.append(finding.format())
        status = "PASS" if self.passed else "FAIL"
        target_total = sum(len(p.targets) for p in self.packages)
        lines.append(
            f"SPEC-010 LIB CMake Export & DAG Audit: {status} "
            f"({len(self.packages)} packages, {target_total} Nova:: targets, "
            f"{len(self.findings)} findings)"
        )
        return "\n".join(lines)


# ---------------------------------------------------------------------------
# Path safety & fail-closed I/O
# ---------------------------------------------------------------------------


def _norm_posix(path_str: str) -> str:
    return path_str.replace("\\", "/")


def _is_reparse_or_symlink(path: Path) -> bool:
    try:
        st = path.lstat()
    except OSError:
        return False
    if stat.S_ISLNK(st.st_mode):
        return True
    file_attrs = getattr(st, "st_file_attributes", 0)
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0x0400)
    return bool(file_attrs & reparse_flag)


def _check_safe_path(root: Path, candidate: Path) -> tuple[bool, str]:
    """Verify candidate is plain (no symlink/junction along relative chain) and inside root."""
    try:
        rel = candidate.relative_to(root)
    except ValueError:
        return False, "path outside repository root"
    cur = root
    for part in rel.parts:
        cur = cur / part
        if _is_reparse_or_symlink(cur):
            return False, f"symlink or reparse point rejected: {_norm_posix(str(cur.relative_to(root)))}"
    try:
        candidate.resolve().relative_to(root.resolve())
    except (ValueError, OSError):
        return False, "resolved path escapes repository root"
    return True, ""


def _read_utf8_safe(root: Path, candidate: Path, rel_label: str, package: str, findings: list[Finding]) -> str | None:
    ok, reason = _check_safe_path(root, candidate)
    if not ok:
        findings.append(
            Finding(
                file=rel_label,
                line=1,
                package=package,
                category="io_safety",
                rule="unsafe_path",
                message=reason,
                evidence=rel_label,
            )
        )
        return None
    if not candidate.is_file():
        findings.append(
            Finding(
                file=rel_label,
                line=1,
                package=package,
                category="io_safety",
                rule="missing_file",
                message="expected CMake file does not exist",
                evidence=rel_label,
            )
        )
        return None
    try:
        return candidate.read_text(encoding="utf-8-sig")
    except (UnicodeError, OSError) as exc:
        findings.append(
            Finding(
                file=rel_label,
                line=1,
                package=package,
                category="io_safety",
                rule="unreadable_file",
                message=f"failed to read UTF-8 CMake file ({type(exc).__name__})",
                evidence=rel_label,
            )
        )
        return None


# ---------------------------------------------------------------------------
# Pure-Python CMake command parser & lightweight local macro/function expander
# ---------------------------------------------------------------------------


def _match_bracket_open(text: str, pos: int) -> int | None:
    """If text[pos:] begins with `[=*[` return the number of `=` signs, else None."""
    if pos >= len(text) or text[pos] != "[":
        return None
    j = pos + 1
    while j < len(text) and text[j] == "=":
        j += 1
    if j < len(text) and text[j] == "[":
        return j - (pos + 1)
    return None


def parse_cmake_commands(text: str, rel_file: str) -> list[CMakeCommand]:
    """Parse CMake source text into a flat list of CMakeCommand records.

    Handles line comments, bracket comments `#[[...]]`/`#[=[...]=]`, bracket
    arguments `[[...]]`/`[=[...]=]`, quoted strings with escapes, and unquoted
    arguments while preserving 1-based starting line numbers.
    """
    src = text.replace("\r\n", "\n").replace("\r", "\n")
    n = len(src)
    i = 0
    line = 1
    commands: list[CMakeCommand] = []

    def advance_to(new_pos: int) -> None:
        nonlocal i, line
        line += src.count("\n", i, new_pos)
        i = new_pos

    def skip_ws_and_comments() -> None:
        nonlocal i, line
        while i < n:
            ch = src[i]
            if ch in " \t\n\r":
                if ch == "\n":
                    line += 1
                i += 1
            elif ch == "#":
                eq = _match_bracket_open(src, i + 1)
                if eq is not None:
                    close = "]" + ("=" * eq) + "]"
                    end = src.find(close, i + 3 + eq)
                    advance_to(n if end == -1 else end + len(close))
                else:
                    nl = src.find("\n", i)
                    advance_to(n if nl == -1 else nl + 1)
            else:
                break

    while i < n:
        skip_ws_and_comments()
        if i >= n:
            break
        if not (src[i].isalpha() or src[i] == "_"):
            # Skip unexpected token safely to avoid infinite loops.
            if src[i] == "\n":
                line += 1
            i += 1
            continue

        cmd_line = line
        start = i
        while i < n and (src[i].isalnum() or src[i] in "_-"):
            i += 1
        cmd_name = src[start:i].lower()

        # Skip horizontal whitespace between command name and `(`.
        while i < n and src[i] in " \t":
            i += 1
        if i >= n or src[i] != "(":
            continue
        i += 1  # consume '('

        args: list[str] = []
        depth = 1
        while i < n and depth > 0:
            skip_ws_and_comments()
            if i >= n:
                break
            ch = src[i]
            if ch == ")":
                depth -= 1
                i += 1
                if depth == 0:
                    break
                args.append(")")
                continue
            if ch == "(":
                depth += 1
                i += 1
                args.append("(")
                continue

            eq = _match_bracket_open(src, i)
            if eq is not None:
                body_start = i + 2 + eq
                close = "]" + ("=" * eq) + "]"
                end = src.find(close, body_start)
                if end == -1:
                    args.append(src[body_start:])
                    advance_to(n)
                else:
                    content = src[body_start:end]
                    if content.startswith("\n"):
                        content = content[1:]
                    args.append(content)
                    advance_to(end + len(close))
                continue

            if ch == '"':
                i += 1
                buf: list[str] = []
                while i < n:
                    c = src[i]
                    if c == "\\" and i + 1 < n:
                        nxt = src[i + 1]
                        if nxt == "\n":
                            line += 1
                            i += 2
                            continue
                        buf.append(nxt)
                        i += 2
                        continue
                    if c == '"':
                        i += 1
                        break
                    if c == "\n":
                        line += 1
                    buf.append(c)
                    i += 1
                args.append("".join(buf))
                continue

            # Unquoted argument (may contain quoted segments or escapes).
            buf = []
            while i < n:
                c = src[i]
                if c in " \t\n\r()#":
                    break
                if c == "\\" and i + 1 < n:
                    buf.append(src[i + 1])
                    if src[i + 1] == "\n":
                        line += 1
                    i += 2
                    continue
                if c == '"':
                    i += 1
                    buf.append('"')
                    while i < n:
                        qc = src[i]
                        if qc == "\\" and i + 1 < n:
                            buf.append(src[i + 1])
                            i += 2
                            continue
                        buf.append(qc)
                        if qc == "\n":
                            line += 1
                        i += 1
                        if qc == '"':
                            break
                    continue
                buf.append(c)
                i += 1
            if buf:
                args.append("".join(buf))

        commands.append(CMakeCommand(name=cmd_name, args=tuple(args), line=cmd_line, file=rel_file))

    return commands


def _substitute_vars(text: str, variables: dict[str, str]) -> str:
    """Resolve simple ${VAR} references using known scalar bindings."""
    if "${" not in text:
        return text

    def repl(match: re.Match[str]) -> str:
        key = match.group(1)
        return variables.get(key, match.group(0))

    prev = text
    for _ in range(4):
        updated = re.sub(r"\$\{([A-Za-z0-9_]+)\}", repl, prev)
        if updated == prev:
            break
        prev = updated
    return prev


def _expand_commands_and_includes(
    root: Path,
    rel_file: str,
    package_hint: str,
    findings: list[Finding],
    *,
    _visited: set[str] | None = None,
) -> tuple[list[CMakeCommand], dict[str, str], list[str]]:
    """Parse a CMake file, follow local relative include(*.cmake), and expand local functions.

    Returns (expanded_commands, scalar_variables, loaded_files).
    """
    visited = set() if _visited is None else _visited
    if rel_file in visited:
        return [], {}, []
    visited.add(rel_file)

    file_path = root / rel_file
    text = _read_utf8_safe(root, file_path, rel_file, package_hint, findings)
    if text is None:
        return [], {}, []

    raw_cmds = parse_cmake_commands(text, rel_file)
    expanded: list[CMakeCommand] = []
    loaded_files: list[str] = [rel_file]
    variables: dict[str, str] = {}
    functions: dict[str, tuple[tuple[str, ...], list[CMakeCommand]]] = {}

    idx = 0
    total = len(raw_cmds)
    while idx < total:
        cmd = raw_cmds[idx]
        if cmd.name in ("function", "macro") and cmd.args:
            fn_name = cmd.args[0].lower()
            fn_params = tuple(cmd.args[1:])
            end_name = "endfunction" if cmd.name == "function" else "endmacro"
            body: list[CMakeCommand] = []
            idx += 1
            depth = 1
            while idx < total and depth > 0:
                inner = raw_cmds[idx]
                if inner.name == cmd.name:
                    depth += 1
                elif inner.name == end_name:
                    depth -= 1
                    if depth == 0:
                        idx += 1
                        break
                body.append(inner)
                idx += 1
            functions[fn_name] = (fn_params, body)
            continue

        if cmd.name == "include" and cmd.args:
            inc_target = _substitute_vars(cmd.args[0], variables)
            expanded.append(cmd)
            if (
                inc_target.lower() not in CMAKE_BUILTIN_MODULES
                and not inc_target.startswith("${")
                and not inc_target.startswith("@")
                and inc_target.lower().endswith(".cmake")
            ):
                inc_path = (file_path.parent / inc_target).resolve()
                try:
                    inc_rel = _norm_posix(str(inc_path.relative_to(root.resolve())))
                except ValueError:
                    findings.append(
                        Finding(
                            file=rel_file,
                            line=cmd.line,
                            package=package_hint,
                            category="io_safety",
                            rule="include_escape",
                            message="CMake include() path escapes repository root",
                            evidence=inc_target,
                        )
                    )
                else:
                    sub_cmds, sub_vars, sub_files = _expand_commands_and_includes(
                        root, inc_rel, package_hint, findings, _visited=visited
                    )
                    expanded.extend(sub_cmds)
                    variables.update(sub_vars)
                    loaded_files.extend(sub_files)
            idx += 1
            continue

        if cmd.name in functions:
            fn_params, fn_body = functions[cmd.name]
            call_vars = dict(variables)
            for p_idx, p_name in enumerate(fn_params):
                if p_idx < len(cmd.args):
                    call_vars[p_name] = _substitute_vars(cmd.args[p_idx], variables)
            extra_args = [
                _substitute_vars(a, variables) for a in cmd.args[len(fn_params):]
            ]
            for body_cmd in fn_body:
                sub_args: list[str] = []
                for a in body_cmd.args:
                    if a == "${ARGN}":
                        sub_args.extend(extra_args)
                    else:
                        sub_args.append(_substitute_vars(a, call_vars))
                expanded.append(
                    CMakeCommand(
                        name=body_cmd.name,
                        args=tuple(sub_args),
                        line=cmd.line,
                        file=cmd.file,
                    )
                )
            idx += 1
            continue

        if cmd.name == "set" and len(cmd.args) >= 2:
            var_name = cmd.args[0]
            # Keep track of simple single-value non-CACHE variable bindings.
            if len(cmd.args) == 2 and cmd.args[1] not in ("PARENT_SCOPE", "CACHE"):
                variables[var_name] = _substitute_vars(cmd.args[1], variables)
            elif len(cmd.args) >= 3 and cmd.args[2] == "CACHE":
                variables[var_name] = _substitute_vars(cmd.args[1], variables)

        expanded.append(cmd)
        idx += 1

    return expanded, variables, loaded_files


# ---------------------------------------------------------------------------
# Package discovery & individual package auditing
# ---------------------------------------------------------------------------


def discover_lib_packages(
    root: Path,
    *,
    require_all_canonical: bool = True,
    findings: list[Finding],
) -> list[str]:
    """Discover all SPEC-010 LIB CMakeLists.txt files under root."""
    discovered: list[str] = []
    seen: set[str] = set()

    for rel in CANONICAL_LIB_PACKAGES:
        p = root / rel
        if p.is_file():
            discovered.append(rel)
            seen.add(rel)
        elif require_all_canonical:
            findings.append(
                Finding(
                    file=rel,
                    line=1,
                    package=Path(rel).parent.as_posix(),
                    category="discovery",
                    rule="missing_canonical_package",
                    message="canonical SPEC-010 LIB CMake package is missing",
                    evidence=rel,
                )
            )

    # Dynamically discover any additional engine/**/library/CMakeLists.txt or
    # engine/**/package/CMakeLists.txt exporting Nova:: targets.
    engine_dir = root / "engine"
    if engine_dir.is_dir():
        for candidate in sorted(engine_dir.rglob("CMakeLists.txt")):
            rel = _norm_posix(str(candidate.relative_to(root)))
            if rel in seen:
                continue
            parts = rel.split("/")
            if len(parts) >= 3 and parts[-2] in ("library", "package"):
                discovered.append(rel)
                seen.add(rel)

    return sorted(discovered)


def _parse_version_tuple(raw: str) -> tuple[int, ...] | None:
    base = raw.split("...")[0].strip()
    m = re.fullmatch(r"(\d+)(?:\.(\d+))?(?:\.(\d+))?", base)
    if not m:
        return None
    return tuple(int(g) for g in m.groups() if g is not None)


def _extract_nova_refs(arg: str) -> list[str]:
    """Extract Nova::Target tokens from a CMake argument (handling generator expressions)."""
    return re.findall(r"Nova::[A-Za-z_][A-Za-z0-9_]*", arg)


def _audit_legacy_and_paths(
    commands: Sequence[CMakeCommand],
    package_name: str,
    findings: list[Finding],
) -> None:
    """Verify no legacy targets, legacy directories, or hardcoded workspace paths exist."""
    link_or_find_cmds = frozenset({
        "target_link_libraries",
        "find_package",
        "find_dependency",
        "add_subdirectory",
        "include",
        "target_include_directories",
        "target_sources",
        "add_library",
        "add_executable",
    })

    for cmd in commands:
        for arg in cmd.args:
            if ABSOLUTE_WORKSPACE_PATH_RE.search(arg):
                findings.append(
                    Finding(
                        file=cmd.file,
                        line=cmd.line,
                        package=package_name,
                        category="export_conventions",
                        rule="hardcoded_workspace_path",
                        message="hardcoded absolute local/workspace path forbidden in CMake package",
                        evidence=arg[:120],
                    )
                )

            if cmd.name not in link_or_find_cmds:
                continue

            # Check legacy path segments in paths/sources/includes.
            if FORBIDDEN_LEGACY_PATH_RE.search(arg):
                findings.append(
                    Finding(
                        file=cmd.file,
                        line=cmd.line,
                        package=package_name,
                        category="legacy_isolation",
                        rule="legacy_path_reference",
                        message="unauthorized reference to legacy engine path or module",
                        evidence=arg[:120],
                    )
                )

            # Check legacy targets/packages.
            if cmd.name in ("target_link_libraries", "find_package", "find_dependency"):
                tokens = re.findall(r"[A-Za-z0-9_:-]+", arg)
                for tok in tokens:
                    if tok.lower() in FORBIDDEN_LEGACY_TARGETS:
                        findings.append(
                            Finding(
                                file=cmd.file,
                                line=cmd.line,
                                package=package_name,
                                category="legacy_isolation",
                                rule="legacy_target_link",
                                message=f"unauthorized dependency on legacy target/package '{tok}'",
                                evidence=f"{cmd.name}({tok})",
                            )
                        )

        # Check BUILD_INTERFACE leaking into INSTALL_INTERFACE or raw absolute paths in PUBLIC includes.
        if cmd.name == "target_include_directories" and len(cmd.args) >= 3:
            visibility = ""
            for arg in cmd.args[1:]:
                if arg in ("PUBLIC", "PRIVATE", "INTERFACE", "SYSTEM", "BEFORE", "AFTER"):
                    if arg in ("PUBLIC", "PRIVATE", "INTERFACE"):
                        visibility = arg
                    continue
                if visibility in ("PUBLIC", "INTERFACE"):
                    if "$<INSTALL_INTERFACE:" in arg and (
                        "CMAKE_CURRENT_SOURCE_DIR" in arg
                        or "CMAKE_CURRENT_BINARY_DIR" in arg
                        or "CMAKE_SOURCE_DIR" in arg
                        or "CMAKE_BINARY_DIR" in arg
                    ):
                        findings.append(
                            Finding(
                                file=cmd.file,
                                line=cmd.line,
                                package=package_name,
                                category="export_conventions",
                                rule="build_tree_install_interface_leak",
                                message="INSTALL_INTERFACE must not embed build/source tree directory variables",
                                evidence=arg[:120],
                            )
                        )
                    elif (
                        "$<BUILD_INTERFACE:" not in arg
                        and "$<INSTALL_INTERFACE:" not in arg
                        and ("CMAKE_CURRENT_SOURCE_DIR" in arg or "CMAKE_CURRENT_BINARY_DIR" in arg)
                    ):
                        findings.append(
                            Finding(
                                file=cmd.file,
                                line=cmd.line,
                                package=package_name,
                                category="export_conventions",
                                rule="unguarded_public_include_dir",
                                message="PUBLIC/INTERFACE include directory uses build/source dir without $<BUILD_INTERFACE:...>",
                                evidence=arg[:120],
                            )
                        )


def _audit_single_package(
    root: Path,
    cmake_rel: str,
    findings: list[Finding],
) -> PackageInfo:
    pkg_dir_rel = _norm_posix(str(Path(cmake_rel).parent))
    commands, variables, _loaded = _expand_commands_and_includes(
        root, cmake_rel, pkg_dir_rel, findings
    )

    # 1. cmake_minimum_required & project()
    min_ver_found = False
    project_name = ""
    project_version = ""
    project_has_cxx = False

    for cmd in commands:
        if cmd.name == "cmake_minimum_required" and "VERSION" in cmd.args:
            v_idx = cmd.args.index("VERSION")
            if v_idx + 1 < len(cmd.args):
                ver = _parse_version_tuple(cmd.args[v_idx + 1])
                min_ver_found = True
                if ver is None or ver[:2] < MIN_CMAKE_VERSION:
                    findings.append(
                        Finding(
                            file=cmd.file,
                            line=cmd.line,
                            package=project_name or pkg_dir_rel,
                            category="export_conventions",
                            rule="cmake_minimum_version",
                            message=f"cmake_minimum_required must be >= {MIN_CMAKE_VERSION[0]}.{MIN_CMAKE_VERSION[1]}",
                            evidence=cmd.args[v_idx + 1],
                        )
                    )
        elif cmd.name == "project" and cmd.args and not project_name:
            project_name = cmd.args[0]
            if "VERSION" in cmd.args:
                v_idx = cmd.args.index("VERSION")
                if v_idx + 1 < len(cmd.args):
                    project_version = cmd.args[v_idx + 1]
            if "LANGUAGES" in cmd.args:
                l_idx = cmd.args.index("LANGUAGES")
                if "CXX" in cmd.args[l_idx + 1:]:
                    project_has_cxx = True

    pkg_label = project_name or pkg_dir_rel
    if not min_ver_found:
        findings.append(
            Finding(
                file=cmake_rel,
                line=1,
                package=pkg_label,
                category="export_conventions",
                rule="missing_cmake_minimum_required",
                message="missing cmake_minimum_required(VERSION ...)",
            )
        )
    if not project_name or not project_name.startswith("Nova"):
        findings.append(
            Finding(
                file=cmake_rel,
                line=1,
                package=pkg_label,
                category="export_conventions",
                rule="invalid_project_name",
                message="LIB CMake package must declare project(Nova<Name> ...)",
                evidence=project_name or "(missing)",
            )
        )
    if not project_version:
        findings.append(
            Finding(
                file=cmake_rel,
                line=1,
                package=pkg_label,
                category="export_conventions",
                rule="missing_project_version",
                message="project() must declare an explicit VERSION",
            )
        )
    if not project_has_cxx:
        findings.append(
            Finding(
                file=cmake_rel,
                line=1,
                package=pkg_label,
                category="export_conventions",
                rule="missing_cxx_language",
                message="project() must declare LANGUAGES CXX",
            )
        )

    # 2. Legacy target/path & hardcoded path hygiene across all commands.
    _audit_legacy_and_paths(commands, pkg_label, findings)

    # 3. Extract libraries, aliases, target properties, links, compile features/options,
    #    install(TARGETS ... EXPORT ...), install(EXPORT ...), config & version files.
    libraries: dict[str, tuple[str, str, int]] = {}  # name -> (kind, file, line)
    aliases: dict[str, str] = {}  # cmake_target -> Nova::ExportName
    target_props: dict[str, dict[str, str]] = {}
    target_links: dict[str, list[str]] = {}
    target_nova_links: dict[str, list[str]] = {}
    target_features: dict[str, set[str]] = {}
    target_options: dict[str, list[str]] = {}
    installed_target_exports: dict[str, str] = {}  # target -> export_set
    export_sets: dict[str, dict[str, str]] = {}  # export_set -> {namespace, destination, file, line}
    cmake_find_packages: list[str] = []

    config_template_rel: str | None = None
    config_template_line = 1
    config_output_name: str | None = None
    config_install_dest: str = ""
    version_file_exact = False
    version_file_name: str | None = None
    installed_files: list[str] = []

    dir_cxx_extensions_off = variables.get("CMAKE_CXX_EXTENSIONS", "").upper() == "OFF"
    dir_disable_pch = variables.get("CMAKE_DISABLE_PRECOMPILE_HEADERS", "").upper() == "ON"
    dir_unity_off = variables.get("CMAKE_UNITY_BUILD", "").upper() == "OFF"
    windows_msvc_only = False

    for cmd in commands:
        if cmd.name == "if":
            joined = " ".join(cmd.args)
            if 'CMAKE_SYSTEM_NAME STREQUAL "Windows"' in joined or (
                "CMAKE_SYSTEM_NAME" in cmd.args and "Windows" in cmd.args and "MSVC" in cmd.args
            ):
                windows_msvc_only = True

        elif cmd.name == "add_library" and len(cmd.args) >= 2:
            tgt = cmd.args[0]
            if cmd.args[1] == "ALIAS" and len(cmd.args) >= 3:
                aliases[cmd.args[2]] = tgt
            elif cmd.args[1] in ("STATIC", "INTERFACE", "SHARED", "OBJECT"):
                libraries[tgt] = (cmd.args[1], cmd.file, cmd.line)

        elif cmd.name == "set_target_properties" and "PROPERTIES" in cmd.args:
            p_idx = cmd.args.index("PROPERTIES")
            tgts = cmd.args[:p_idx]
            kv = cmd.args[p_idx + 1:]
            for tgt in tgts:
                props = target_props.setdefault(tgt, {})
                for k_i in range(0, len(kv) - 1, 2):
                    props[kv[k_i]] = kv[k_i + 1]

        elif cmd.name == "target_link_libraries" and len(cmd.args) >= 2:
            tgt = cmd.args[0]
            all_list = target_links.setdefault(tgt, [])
            nova_list = target_nova_links.setdefault(tgt, [])
            for arg in cmd.args[1:]:
                if arg in LINK_KEYWORDS:
                    continue
                all_list.append(arg)
                for ref in _extract_nova_refs(arg):
                    if ref not in nova_list:
                        nova_list.append(ref)

        elif cmd.name == "target_compile_features" and len(cmd.args) >= 2:
            tgt = cmd.args[0]
            feats = target_features.setdefault(tgt, set())
            for arg in cmd.args[1:]:
                if arg not in ("PUBLIC", "PRIVATE", "INTERFACE"):
                    feats.add(arg)

        elif cmd.name == "target_compile_options" and len(cmd.args) >= 2:
            tgt = cmd.args[0]
            opts = target_options.setdefault(tgt, [])
            for arg in cmd.args[1:]:
                if arg not in ("PUBLIC", "PRIVATE", "INTERFACE", "BEFORE"):
                    opts.append(arg)

        elif cmd.name == "find_package" and cmd.args:
            dep_pkg = cmd.args[0]
            if dep_pkg.startswith("Nova") and dep_pkg not in cmake_find_packages:
                cmake_find_packages.append(dep_pkg)

        elif cmd.name == "install" and cmd.args:
            mode = cmd.args[0].upper()
            if mode == "TARGETS" and "EXPORT" in cmd.args:
                exp_idx = cmd.args.index("EXPORT")
                if exp_idx + 1 < len(cmd.args):
                    export_set = cmd.args[exp_idx + 1]
                    for t_arg in cmd.args[1:exp_idx]:
                        if t_arg.isupper() and t_arg in ("RUNTIME", "LIBRARY", "ARCHIVE", "FILE_SET"):
                            break
                        installed_target_exports[t_arg] = export_set
            elif mode == "EXPORT" and len(cmd.args) >= 2:
                export_set = cmd.args[1]
                namespace = ""
                destination = ""
                if "NAMESPACE" in cmd.args:
                    ns_idx = cmd.args.index("NAMESPACE")
                    if ns_idx + 1 < len(cmd.args):
                        namespace = cmd.args[ns_idx + 1]
                if "DESTINATION" in cmd.args:
                    d_idx = cmd.args.index("DESTINATION")
                    if d_idx + 1 < len(cmd.args):
                        destination = _substitute_vars(cmd.args[d_idx + 1], variables)
                export_sets[export_set] = {
                    "namespace": namespace,
                    "destination": destination,
                    "file": cmd.file,
                    "line": str(cmd.line),
                }
            elif mode == "FILES":
                for arg in cmd.args[1:]:
                    if arg == "DESTINATION":
                        break
                    installed_files.append(_substitute_vars(arg, variables))

        elif cmd.name == "configure_package_config_file" and len(cmd.args) >= 2:
            raw_in = _substitute_vars(cmd.args[0], variables)
            raw_out = _substitute_vars(cmd.args[1], variables)
            in_clean = raw_in.replace("${CMAKE_CURRENT_LIST_DIR}/", "").replace("${CMAKE_CURRENT_SOURCE_DIR}/", "")
            config_template_rel = _norm_posix(str(Path(cmd.file).parent / in_clean))
            config_template_line = cmd.line
            config_output_name = Path(raw_out).name
            if "INSTALL_DESTINATION" in cmd.args:
                d_idx = cmd.args.index("INSTALL_DESTINATION")
                if d_idx + 1 < len(cmd.args):
                    config_install_dest = _norm_posix(_substitute_vars(cmd.args[d_idx + 1], variables)).strip("/")

        elif cmd.name == "write_basic_package_version_file" and cmd.args:
            version_file_name = Path(_substitute_vars(cmd.args[0], variables)).name
            if "COMPATIBILITY" in cmd.args:
                c_idx = cmd.args.index("COMPATIBILITY")
                if c_idx + 1 < len(cmd.args) and cmd.args[c_idx + 1] == "ExactVersion":
                    version_file_exact = True

    # 4. Validate each installed/exported target.
    if not installed_target_exports:
        findings.append(
            Finding(
                file=cmake_rel,
                line=1,
                package=pkg_label,
                category="export_conventions",
                rule="no_exported_targets",
                message="LIB package installs zero exported targets",
            )
        )

    target_infos: list[TargetInfo] = []
    for tgt_name, export_set in sorted(installed_target_exports.items()):
        kind, tgt_file, tgt_line = libraries.get(tgt_name, ("UNKNOWN", cmake_rel, 1))
        props = target_props.get(tgt_name, {})
        export_name = props.get("EXPORT_NAME", "")
        alias_name = aliases.get(tgt_name, "")

        if not export_name:
            findings.append(
                Finding(
                    file=tgt_file,
                    line=tgt_line,
                    package=pkg_label,
                    category="export_conventions",
                    rule="missing_export_name",
                    message=f"exported target '{tgt_name}' missing EXPORT_NAME property",
                    evidence=tgt_name,
                )
            )
        expected_qualified = f"Nova::{export_name}" if export_name else f"Nova::{tgt_name}"
        if alias_name != expected_qualified:
            findings.append(
                Finding(
                    file=tgt_file,
                    line=tgt_line,
                    package=pkg_label,
                    category="export_conventions",
                    rule="missing_nova_alias",
                    message=f"exported target '{tgt_name}' must define ALIAS '{expected_qualified}'",
                    evidence=alias_name or "(none)",
                )
            )

        if export_set not in export_sets:
            findings.append(
                Finding(
                    file=tgt_file,
                    line=tgt_line,
                    package=pkg_label,
                    category="export_conventions",
                    rule="missing_install_export",
                    message=f"install(TARGETS {tgt_name} EXPORT {export_set}) has no matching install(EXPORT {export_set})",
                    evidence=export_set,
                )
            )

        # C++20 compile feature check.
        if "cxx_std_20" not in target_features.get(tgt_name, set()):
            # Nova::Services inherits cxx_std_20 via PUBLIC Nova::Modules / Nova::Runtime.
            if not any(dep in ("Nova::Modules", "Nova::Runtime") for dep in target_nova_links.get(tgt_name, [])):
                findings.append(
                    Finding(
                        file=tgt_file,
                        line=tgt_line,
                        package=pkg_label,
                        category="export_conventions",
                        rule="missing_cxx_std_20",
                        message=f"target '{tgt_name}' must require cxx_std_20",
                        evidence=tgt_name,
                    )
                )

        # Static library build hygiene (CXX_EXTENSIONS OFF, PCH OFF, UNITY OFF, no-exceptions/no-RTTI).
        if kind == "STATIC":
            cxx_ext_off = props.get("CXX_EXTENSIONS", "").upper() == "OFF" or dir_cxx_extensions_off
            pch_off = props.get("DISABLE_PRECOMPILE_HEADERS", "").upper() == "ON" or dir_disable_pch
            unity_off = props.get("UNITY_BUILD", "").upper() == "OFF" or dir_unity_off
            if not cxx_ext_off:
                findings.append(
                    Finding(
                        file=tgt_file,
                        line=tgt_line,
                        package=pkg_label,
                        category="export_conventions",
                        rule="cxx_extensions_not_off",
                        message=f"static target '{tgt_name}' must disable CXX_EXTENSIONS",
                        evidence=tgt_name,
                    )
                )
            if not pch_off:
                findings.append(
                    Finding(
                        file=tgt_file,
                        line=tgt_line,
                        package=pkg_label,
                        category="export_conventions",
                        rule="pch_not_disabled",
                        message=f"static target '{tgt_name}' must set DISABLE_PRECOMPILE_HEADERS ON",
                        evidence=tgt_name,
                    )
                )
            if not unity_off:
                findings.append(
                    Finding(
                        file=tgt_file,
                        line=tgt_line,
                        package=pkg_label,
                        category="export_conventions",
                        rule="unity_build_not_off",
                        message=f"static target '{tgt_name}' must set UNITY_BUILD OFF",
                        evidence=tgt_name,
                    )
                )

            opts = set(target_options.get(tgt_name, []))
            has_msvc_no_exc = "/EHs-c-" in opts and "/GR-" in opts
            has_posix_no_exc = "-fno-exceptions" in opts and "-fno-rtti" in opts
            if not has_msvc_no_exc:
                findings.append(
                    Finding(
                        file=tgt_file,
                        line=tgt_line,
                        package=pkg_label,
                        category="export_conventions",
                        rule="missing_msvc_no_exceptions_rtti",
                        message=f"static target '{tgt_name}' must disable MSVC exceptions (/EHs-c-) and RTTI (/GR-)",
                        evidence=tgt_name,
                    )
                )
            if not windows_msvc_only and not has_posix_no_exc:
                findings.append(
                    Finding(
                        file=tgt_file,
                        line=tgt_line,
                        package=pkg_label,
                        category="export_conventions",
                        rule="missing_posix_no_exceptions_rtti",
                        message=f"cross-platform static target '{tgt_name}' must pass -fno-exceptions and -fno-rtti",
                        evidence=tgt_name,
                    )
                )

        target_infos.append(
            TargetInfo(
                cmake_name=tgt_name,
                export_name=export_name,
                qualified_name=expected_qualified,
                kind=kind,
                export_set=export_set,
                package=pkg_label,
                file=tgt_file,
                line=tgt_line,
                linked_nova_targets=tuple(sorted(set(target_nova_links.get(tgt_name, [])))),
                linked_all_targets=tuple(target_links.get(tgt_name, [])),
            )
        )

    # 5. Validate every install(EXPORT ...) has NAMESPACE Nova:: and a valid destination.
    for exp_set, info in sorted(export_sets.items()):
        exp_line = int(info["line"])
        if info["namespace"] != "Nova::":
            findings.append(
                Finding(
                    file=info["file"],
                    line=exp_line,
                    package=pkg_label,
                    category="export_conventions",
                    rule="invalid_export_namespace",
                    message=f"install(EXPORT {exp_set}) must use NAMESPACE Nova::",
                    evidence=info["namespace"] or "(missing)",
                )
            )
        if not info["destination"]:
            findings.append(
                Finding(
                    file=info["file"],
                    line=exp_line,
                    package=pkg_label,
                    category="export_conventions",
                    rule="missing_export_destination",
                    message=f"install(EXPORT {exp_set}) missing DESTINATION",
                    evidence=exp_set,
                )
            )
        elif config_install_dest and _norm_posix(info["destination"]).strip("/") != config_install_dest:
            findings.append(
                Finding(
                    file=info["file"],
                    line=exp_line,
                    package=pkg_label,
                    category="export_conventions",
                    rule="export_destination_mismatch",
                    message=(
                        f"install(EXPORT {exp_set}) DESTINATION '{info['destination']}' does not match "
                        f"configure_package_config_file INSTALL_DESTINATION '{config_install_dest}'"
                    ),
                    evidence=f"{info['destination']} != {config_install_dest}",
                )
            )

    # 6. Validate configure_package_config_file + write_basic_package_version_file + install(FILES ...).
    expected_config = f"{pkg_label}Config.cmake"
    expected_version = f"{pkg_label}ConfigVersion.cmake"
    if config_template_rel is None or config_output_name != expected_config:
        findings.append(
            Finding(
                file=cmake_rel,
                line=config_template_line,
                package=pkg_label,
                category="config_conventions",
                rule="missing_config_file_generation",
                message=f"package must call configure_package_config_file() generating {expected_config}",
                evidence=config_output_name or "(missing)",
            )
        )
    if version_file_name != expected_version or not version_file_exact:
        findings.append(
            Finding(
                file=cmake_rel,
                line=1,
                package=pkg_label,
                category="config_conventions",
                rule="missing_exact_version_file",
                message=f"package must call write_basic_package_version_file({expected_version} COMPATIBILITY ExactVersion)",
                evidence=version_file_name or "(missing)",
            )
        )

    installed_basenames = {Path(p).name for p in installed_files}
    for req_file in (expected_config, expected_version):
        if req_file not in installed_basenames:
            findings.append(
                Finding(
                    file=cmake_rel,
                    line=1,
                    package=pkg_label,
                    category="config_conventions",
                    rule="uninstalled_config_file",
                    message=f"generated package file '{req_file}' is not installed via install(FILES ...)",
                    evidence=req_file,
                )
            )

    # 7. Audit Nova*Config.cmake.in template!
    config_find_packages: list[str] = []
    config_included_exports: list[str] = []

    if config_template_rel is not None:
        cfg_text = _read_utf8_safe(root, root / config_template_rel, config_template_rel, pkg_label, findings)
        if cfg_text is not None:
            if "@PACKAGE_INIT@" not in cfg_text:
                findings.append(
                    Finding(
                        file=config_template_rel,
                        line=1,
                        package=pkg_label,
                        category="config_conventions",
                        rule="missing_package_init",
                        message="Config.cmake.in must begin with @PACKAGE_INIT@",
                    )
                )

            cfg_cmds = parse_cmake_commands(cfg_text, config_template_rel)
            _audit_legacy_and_paths(cfg_cmds, pkg_label, findings)

            cfg_vars: dict[str, str] = {}
            has_check_required = False
            guarded_targets: set[str] = set()
            cfg_shipping_guard = False

            for cmd in cfg_cmds:
                if cmd.name == "set" and len(cmd.args) == 2:
                    cfg_vars[cmd.args[0]] = _substitute_vars(cmd.args[1], cfg_vars)
                elif cmd.name == "check_required_components" and cmd.args:
                    if cmd.args[0] == pkg_label:
                        has_check_required = True
                elif cmd.name == "include" and cmd.args:
                    inc_val = _substitute_vars(cmd.args[0], cfg_vars)
                    m_exp = re.search(r"([A-Za-z0-9_]+Targets)\.cmake$", inc_val)
                    if m_exp and m_exp.group(1) not in config_included_exports:
                        config_included_exports.append(m_exp.group(1))
                elif cmd.name in ("find_package", "find_dependency") and cmd.args:
                    dep_pkg = cmd.args[0]
                    if dep_pkg.startswith("Nova") and dep_pkg not in config_find_packages:
                        config_find_packages.append(dep_pkg)
                elif cmd.name == "if":
                    for i_arg, tok in enumerate(cmd.args):
                        if tok == "TARGET" and i_arg + 1 < len(cmd.args):
                            guarded_targets.add(cmd.args[i_arg + 1])
                    if "NOVA_SHIPPING" in " ".join(cmd.args):
                        cfg_shipping_guard = True

            if not has_check_required:
                findings.append(
                    Finding(
                        file=config_template_rel,
                        line=1,
                        package=pkg_label,
                        category="config_conventions",
                        rule="missing_check_required_components",
                        message=f"Config.cmake.in must call check_required_components({pkg_label})",
                    )
                )

            for exp_set in sorted(export_sets):
                if exp_set not in config_included_exports:
                    findings.append(
                        Finding(
                            file=config_template_rel,
                            line=1,
                            package=pkg_label,
                            category="config_conventions",
                            rule="missing_targets_include",
                            message=f"Config.cmake.in does not include exported target set '{exp_set}.cmake'",
                            evidence=exp_set,
                        )
                    )

            # Verify duplicate-target origin guard exists for at least one primary exported target.
            pkg_qualified_targets = {t.qualified_name for t in target_infos}
            if pkg_qualified_targets and not (pkg_qualified_targets & guarded_targets):
                findings.append(
                    Finding(
                        file=config_template_rel,
                        line=1,
                        package=pkg_label,
                        category="config_conventions",
                        rule="missing_duplicate_import_guard",
                        message="Config.cmake.in must guard against duplicate/conflicting target imports via if(TARGET Nova::...)",
                        evidence=", ".join(sorted(pkg_qualified_targets)),
                    )
                )

            # Verify every upstream Nova* package found in CMakeLists.txt is also re-declared
            # in Config.cmake.in so consumers get transitive dependency verification.
            for upstream_pkg in cmake_find_packages:
                if upstream_pkg not in config_find_packages:
                    findings.append(
                        Finding(
                            file=config_template_rel,
                            line=1,
                            package=pkg_label,
                            category="config_conventions",
                            rule="missing_config_dependency",
                            message=f"CMakeLists.txt depends on '{upstream_pkg}' but Config.cmake.in does not re-declare it via find_package/find_dependency",
                            evidence=upstream_pkg,
                        )
                    )

            # Dev-only package must enforce NOVA_SHIPPING guard in both CMakeLists.txt and Config.cmake.in.
            if pkg_label in DEV_ONLY_PACKAGES:
                cmake_has_shipping_fatal = False
                for idx_c, c in enumerate(commands):
                    if c.name == "if" and "NOVA_SHIPPING" in " ".join(c.args):
                        for follow in commands[idx_c + 1: idx_c + 5]:
                            if follow.name == "message" and "FATAL_ERROR" in follow.args:
                                cmake_has_shipping_fatal = True
                                break
                if not cmake_has_shipping_fatal:
                    findings.append(
                        Finding(
                            file=cmake_rel,
                            line=1,
                            package=pkg_label,
                            category="dev_isolation",
                            rule="missing_cmake_shipping_guard",
                            message="dev-only package must fail with FATAL_ERROR when NOVA_SHIPPING is enabled",
                        )
                    )
                if not cfg_shipping_guard:
                    findings.append(
                        Finding(
                            file=config_template_rel,
                            line=1,
                            package=pkg_label,
                            category="dev_isolation",
                            rule="missing_config_shipping_guard",
                            message="dev-only Config.cmake.in must reject NOVA_SHIPPING consumers",
                        )
                    )

    return PackageInfo(
        name=pkg_label,
        version=project_version,
        cmake_file=cmake_rel,
        config_template=config_template_rel,
        dev_only=pkg_label in DEV_ONLY_PACKAGES,
        targets=tuple(target_infos),
        export_sets=export_sets,
        cmake_find_packages=tuple(sorted(set(cmake_find_packages))),
        config_find_packages=tuple(sorted(set(config_find_packages))),
        config_included_exports=tuple(sorted(set(config_included_exports))),
    )


# ---------------------------------------------------------------------------
# Cross-package DAG, layer monotonicity, and dev-isolation checks
# ---------------------------------------------------------------------------


def _audit_dependency_graphs(
    packages: Sequence[PackageInfo],
    findings: list[Finding],
) -> tuple[dict[str, list[str]], dict[str, list[str]], tuple[str, ...], tuple[str, ...]]:
    pkg_by_name: dict[str, PackageInfo] = {}
    tgt_by_name: dict[str, TargetInfo] = {}

    for pkg in packages:
        if pkg.name in pkg_by_name:
            findings.append(
                Finding(
                    file=pkg.cmake_file,
                    line=1,
                    package=pkg.name,
                    category="discovery",
                    rule="duplicate_package_name",
                    message=f"duplicate Nova package '{pkg.name}' also defined in {pkg_by_name[pkg.name].cmake_file}",
                    evidence=pkg.name,
                )
            )
        else:
            pkg_by_name[pkg.name] = pkg

        for tgt in pkg.targets:
            if tgt.qualified_name in tgt_by_name:
                findings.append(
                    Finding(
                        file=tgt.file,
                        line=tgt.line,
                        package=pkg.name,
                        category="export_conventions",
                        rule="duplicate_target_name",
                        message=f"duplicate exported target '{tgt.qualified_name}' also exported by {tgt_by_name[tgt.qualified_name].package}",
                        evidence=tgt.qualified_name,
                    )
                )
            else:
                tgt_by_name[tgt.qualified_name] = tgt

    # Build target DAG & validate target edges.
    target_dag: dict[str, list[str]] = {}
    for tgt_name, tgt in sorted(tgt_by_name.items()):
        deps = list(tgt.linked_nova_targets)
        target_dag[tgt_name] = deps

        allowed = ALLOWED_TARGET_DEPS.get(tgt_name)
        src_layer = TARGET_LAYERS.get(tgt_name)

        for dep in deps:
            if dep == tgt_name:
                findings.append(
                    Finding(
                        file=tgt.file,
                        line=tgt.line,
                        package=tgt.package,
                        category="dependency_dag",
                        rule="self_dependency",
                        message=f"target '{tgt_name}' links to itself",
                        evidence=dep,
                    )
                )
                continue

            if dep not in tgt_by_name and dep not in EXTERNAL_NOVA_TARGETS:
                findings.append(
                    Finding(
                        file=tgt.file,
                        line=tgt.line,
                        package=tgt.package,
                        category="dependency_dag",
                        rule="unknown_nova_target",
                        message=f"target '{tgt_name}' links unknown or unexported target '{dep}'",
                        evidence=f"{tgt_name} -> {dep}",
                    )
                )
                continue

            if dep in DEV_ONLY_TARGETS and tgt.package not in DEV_ONLY_PACKAGES:
                findings.append(
                    Finding(
                        file=tgt.file,
                        line=tgt.line,
                        package=tgt.package,
                        category="dev_isolation",
                        rule="shipping_links_dev_target",
                        message=f"shipping target '{tgt_name}' must never link dev-only target '{dep}'",
                        evidence=f"{tgt_name} -> {dep}",
                    )
                )

            dep_layer = TARGET_LAYERS.get(dep)
            if src_layer is not None and dep_layer is not None and dep_layer >= src_layer:
                # Note: layer 0 targets (Runtime/Modules/Metadata) have no dependencies at all;
                # any dep with layer >= src_layer is an upward or same-layer inversion unless
                # explicitly authorized (none of our authorized edges violate strict downward order
                # except none—every single authorized edge has dep_layer < src_layer!).
                findings.append(
                    Finding(
                        file=tgt.file,
                        line=tgt.line,
                        package=tgt.package,
                        category="dependency_dag",
                        rule="upward_target_dependency",
                        message=(
                            f"upward/same-layer dependency forbidden: '{tgt_name}' (layer {src_layer}) "
                            f"-> '{dep}' (layer {dep_layer})"
                        ),
                        evidence=f"{tgt_name} -> {dep}",
                    )
                )
            elif allowed is not None and dep not in allowed:
                findings.append(
                    Finding(
                        file=tgt.file,
                        line=tgt.line,
                        package=tgt.package,
                        category="dependency_dag",
                        rule="unauthorized_target_dependency",
                        message=f"target '{tgt_name}' is not authorized to depend on '{dep}'",
                        evidence=f"{tgt_name} -> {dep}",
                    )
                )

            # Cross-package target links must be backed by find_package() for the owning package.
            dep_owner = tgt_by_name[dep].package if dep in tgt_by_name else None
            if dep_owner and dep_owner != tgt.package:
                owner_pkg_info = pkg_by_name[tgt.package]
                if dep_owner not in owner_pkg_info.cmake_find_packages:
                    findings.append(
                        Finding(
                            file=tgt.file,
                            line=tgt.line,
                            package=tgt.package,
                            category="export_conventions",
                            rule="undeclared_package_dependency",
                            message=(
                                f"target '{tgt_name}' links cross-package target '{dep}' (from {dep_owner}) "
                                f"without find_package({dep_owner})"
                            ),
                            evidence=f"{tgt_name} -> {dep}",
                        )
                    )

    # Build package DAG & validate package-level edges (CMakeLists.txt + Config.cmake.in).
    package_dag: dict[str, list[str]] = {}
    for pkg_name, pkg in sorted(pkg_by_name.items()):
        combined_deps = sorted(set(pkg.cmake_find_packages) | set(pkg.config_find_packages))
        package_dag[pkg_name] = combined_deps

        allowed_pkgs = ALLOWED_PACKAGE_DEPS.get(pkg_name)
        src_layer = PACKAGE_LAYERS.get(pkg_name)

        for dep_pkg in combined_deps:
            if dep_pkg == pkg_name:
                findings.append(
                    Finding(
                        file=pkg.cmake_file,
                        line=1,
                        package=pkg_name,
                        category="dependency_dag",
                        rule="self_package_dependency",
                        message=f"package '{pkg_name}' depends on itself",
                        evidence=dep_pkg,
                    )
                )
                continue

            if dep_pkg not in pkg_by_name and dep_pkg not in EXTERNAL_NOVA_PACKAGES:
                findings.append(
                    Finding(
                        file=pkg.cmake_file,
                        line=1,
                        package=pkg_name,
                        category="dependency_dag",
                        rule="unknown_nova_package",
                        message=f"package '{pkg_name}' depends on unknown Nova package '{dep_pkg}'",
                        evidence=f"{pkg_name} -> {dep_pkg}",
                    )
                )
                continue

            if dep_pkg in DEV_ONLY_PACKAGES and pkg_name not in DEV_ONLY_PACKAGES:
                findings.append(
                    Finding(
                        file=pkg.cmake_file,
                        line=1,
                        package=pkg_name,
                        category="dev_isolation",
                        rule="shipping_finds_dev_package",
                        message=f"shipping package '{pkg_name}' must never depend on dev-only package '{dep_pkg}'",
                        evidence=f"{pkg_name} -> {dep_pkg}",
                    )
                )

            dep_layer = PACKAGE_LAYERS.get(dep_pkg)
            if allowed_pkgs is not None and dep_pkg not in allowed_pkgs:
                is_upward = (
                    src_layer is not None
                    and dep_layer is not None
                    and dep_layer >= src_layer
                )
                findings.append(
                    Finding(
                        file=pkg.cmake_file,
                        line=1,
                        package=pkg_name,
                        category="dependency_dag",
                        rule="upward_package_dependency" if is_upward else "unauthorized_package_dependency",
                        message=(
                            f"package '{pkg_name}' (layer {src_layer}) is not authorized to depend on "
                            f"'{dep_pkg}' (layer {dep_layer})"
                        ),
                        evidence=f"{pkg_name} -> {dep_pkg}",
                    )
                )

    # Topological acyclicity check on target DAG.
    topo_targets: tuple[str, ...] = ()
    try:
        internal_target_graph = {
            t: [d for d in deps if d in tgt_by_name]
            for t, deps in sorted(target_dag.items())
        }
        topo_targets = tuple(TopologicalSorter(internal_target_graph).static_order())
    except CycleError as exc:
        cycle = " -> ".join(exc.args[1]) if len(exc.args) > 1 else str(exc)
        findings.append(
            Finding(
                file="CMakeLists.txt",
                line=1,
                package="DAG",
                category="dependency_dag",
                rule="target_dependency_cycle",
                message="cycle detected in Nova::* target dependency graph",
                evidence=cycle,
            )
        )

    # Topological acyclicity check on package DAG.
    topo_packages: tuple[str, ...] = ()
    try:
        internal_pkg_graph = {
            p: [d for d in deps if d in pkg_by_name]
            for p, deps in sorted(package_dag.items())
        }
        topo_packages = tuple(TopologicalSorter(internal_pkg_graph).static_order())
    except CycleError as exc:
        cycle = " -> ".join(exc.args[1]) if len(exc.args) > 1 else str(exc)
        findings.append(
            Finding(
                file="CMakeLists.txt",
                line=1,
                package="DAG",
                category="dependency_dag",
                rule="package_dependency_cycle",
                message="cycle detected in Nova* package dependency graph",
                evidence=cycle,
            )
        )

    return target_dag, package_dag, topo_targets, topo_packages


# ---------------------------------------------------------------------------
# Public entrypoint & CLI
# ---------------------------------------------------------------------------


def default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def audit_cmake_exports(
    repo_root: Path,
    *,
    package_files: Sequence[str] | None = None,
    require_all_canonical: bool = True,
) -> AuditReport:
    resolved_root = repo_root.resolve()
    findings: list[Finding] = []

    if package_files is None:
        cmake_files = discover_lib_packages(
            resolved_root,
            require_all_canonical=require_all_canonical,
            findings=findings,
        )
    else:
        cmake_files = [_norm_posix(p).strip("/") for p in package_files]

    packages: list[PackageInfo] = []
    for cmake_rel in cmake_files:
        packages.append(_audit_single_package(resolved_root, cmake_rel, findings))

    packages.sort(key=lambda p: (PACKAGE_LAYERS.get(p.name, 99), p.name, p.cmake_file))
    target_dag, package_dag, topo_targets, topo_packages = _audit_dependency_graphs(packages, findings)

    findings.sort(key=lambda f: (f.file, f.line, f.category, f.rule, f.package, f.evidence))

    return AuditReport(
        schema=SCHEMA_VERSION,
        repo_root=_norm_posix(str(resolved_root)),
        packages=tuple(packages),
        target_dag=target_dag,
        package_dag=package_dag,
        topological_target_order=topo_targets,
        topological_package_order=topo_packages,
        findings=tuple(findings),
    )


def _safe_print(text: str, *, stream=None) -> None:
    target = sys.stdout if stream is None else stream
    try:
        print(text, file=target)
    except UnicodeEncodeError:
        encoding = getattr(target, "encoding", None) or "utf-8"
        print(text.encode(encoding, "backslashreplace").decode(encoding), file=target)


def main(argv: Sequence[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Audit NovaEngine SPEC-010 LIB CMake exports, dependency DAG, and legacy isolation."
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=default_repo_root(),
        help="Repository root directory (defaults to auto-detected NovaEngine root).",
    )
    parser.add_argument(
        "--package",
        action="append",
        dest="packages",
        help="Optional relative path to a package CMakeLists.txt (repeatable).",
    )
    parser.add_argument(
        "--allow-missing-packages",
        action="store_true",
        help="Do not fail if canonical SPEC-010 LIB packages are absent.",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        dest="as_json",
        help="Emit deterministic JSON report to stdout.",
    )
    parser.add_argument(
        "--out",
        type=Path,
        default=None,
        help="Optional path to write the deterministic JSON report.",
    )
    parser.add_argument(
        "--verbose",
        action="store_true",
        help="Include package inventory, DAG edges, and topological order in text output.",
    )
    args = parser.parse_args(argv)

    report = audit_cmake_exports(
        args.repo_root,
        package_files=args.packages,
        require_all_canonical=not args.allow_missing_packages,
    )

    serialized = json.dumps(report.to_dict(), indent=2, sort_keys=True) + "\n"
    if args.out is not None:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(serialized, encoding="utf-8", newline="\n")

    if args.as_json:
        sys.stdout.write(serialized)
    else:
        _safe_print(report.to_text(verbose=args.verbose))

    return 0 if report.passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
