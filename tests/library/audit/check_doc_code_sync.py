"""Read-only SPEC-010 documentation-to-code synchronization auditor.

Audits:
  - specs/010-library/contracts/*
  - ci/library/*/README.md
  - tests/library/platform/*/README.md

Verifies that every target document references real existing scripts, repo paths,
relative Markdown links and heading anchors, CMake source directories and exported
Nova* packages/targets, versioned `nova.*.vN` schema identifiers, valid JSON
contract examples, and real CLI subcommands and flags (resolved statically via
Python AST and Node `parseArgs` inspection without executing target scripts).

Pure Python 3.11+ standard library only; strictly read-only on the scanned repo.
"""
from __future__ import annotations

import argparse
import ast
from dataclasses import asdict, dataclass
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import stat
import sys
from typing import Any

SCHEMA_VERSION = "nova.library.audit.doc_code_sync.v1"

DEFAULT_DOC_GLOBS: tuple[str, ...] = (
    "specs/010-library/contracts/*.md",
    "ci/library/*/README.md",
    "tests/library/platform/*/README.md",
)

# Known repository top-level directories for bare path extraction.
_REPO_TOP_DIRS: tuple[str, ...] = (
    "scripts",
    "tools",
    "tests",
    "engine",
    "cmake",
    "shells",
    "templates",
    "ci",
    "specs",
    "docs",
    "sdk",
    "reports",
)

_SKIP_DIR_NAMES: frozenset[str] = frozenset({
    ".git",
    "__pycache__",
    ".pytest_cache",
    ".mypy_cache",
    "node_modules",
    "build",
    "out",
})

_LINK_RE = re.compile(r"(?<!\!)\[[^\]]*\]\(([^)]+)\)")
_HEADING_RE = re.compile(r"^#{1,6}\s+(.+?)\s*#*\s*$")
_FENCE_RE = re.compile(r"^\s*(`{3,}|~{3,})\s*([A-Za-z0-9_+-]*)")
_INLINE_CODE_RE = re.compile(r"`([^`\n]+)`")

# Match repo-relative file paths (including extensions) not preceded by a variable or slash.
_REPO_FILE_RE = re.compile(
    r"(?<![A-Za-z0-9_$/\\.-])"
    r"((?:"
    + "|".join(_REPO_TOP_DIRS)
    + r")/[A-Za-z0-9_./-]+\.(?:py|cjs|js|hpp|h|cpp|mm|cs|csproj|cmake|in|json|md|txt|xml|html|png|das|slang))"
    r"(?![A-Za-z0-9_./-])"
)

# Installed tool paths in sdk.md like $out/tools/share/NovaMetadata/library_metadata.py
_INSTALLED_TOOL_RE = re.compile(
    r"\$[A-Za-z_][A-Za-z0-9_]*/tools/share/(Nova[A-Za-z0-9_]+)/([A-Za-z0-9_.-]+\.py)"
)

# PowerShell literal variable assignment inside code blocks: $var = 'value' or "value"
_PS_VAR_ASSIGN_RE = re.compile(
    r"^\s*\$([A-Za-z_][A-Za-z0-9_]*)\s*=\s*['\"]([^'\"]+)['\"]\s*$"
)
# PowerShell array variable assignment: $diagnostic = @('--package', $package, ...)
_PS_ARRAY_ASSIGN_RE = re.compile(
    r"^\s*\$([A-Za-z_][A-Za-z0-9_]*)\s*=\s*@\((.*)"
)

# CMake commands & package/target checks inside code blocks.
_CMAKE_SOURCE_RE = re.compile(r"\bcmake\s+-S\s+['\"]?([^\s'\"]+)['\"]?")
_CMAKE_FIND_PACKAGE_RE = re.compile(r"\bfind_package\(\s*(Nova[A-Za-z0-9_]+)\b")
_CMAKE_NOVA_TARGET_RE = re.compile(r"\b(Nova::[A-Za-z0-9_]+)\b")

# Versioned Nova schema identifiers (e.g. nova.platform.mobile_web.session.v1)
_VERSIONED_SCHEMA_RE = re.compile(r"\bnova\.[a-z][a-z0-9_]*(?:\.[a-z0-9_]+)+\.v\d+\b")

# Python/Node CLI invocations in code blocks or inline code.
_CLI_INVOCATION_RE = re.compile(
    r"(?:^|[;&|]\s*|\$\w+\s*=\s*)"
    r"(?P<runner>python3?(?:\s+-[A-Za-z]+)*|node)\s+"
    r"(?P<script>['\"]?[^\s'\"`]+['\"]?)"
    r"(?P<rest>.*)$"
)

# Bare script invocation in inline code, e.g. `verify_mobile.py verify-gate`
# or `tools/project_builder/nova_platform.py export --target android`
_BARE_SCRIPT_CMD_RE = re.compile(
    r"^(?P<script>(?:[A-Za-z0-9_./-]+/)?[A-Za-z0-9_-]+\.(?:py|cjs))"
    r"(?:\s+(?P<rest>.+))?$"
)

_UNITTEST_FLAGS: frozenset[str] = frozenset({
    "-v",
    "--verbose",
    "-q",
    "--quiet",
    "-f",
    "--failfast",
    "-c",
    "--catch",
    "-b",
    "--buffer",
    "-k",
    "--locals",
    "--durations",
})

_COMMON_HELP_FLAGS: frozenset[str] = frozenset({"-h", "--help"})

_PLACEHOLDER_PATTERNS: tuple[re.Pattern[str], ...] = (
    re.compile(r"<[^>]+>"),
    re.compile(r"\bTASK-\d+-NN\b"),
    re.compile(r"\{[^}]+\}"),
    re.compile(r"\*"),
)


class DocCodeSyncError(ValueError):
    """Raised on invalid CLI inputs or invalid repository roots."""


@dataclass(frozen=True)
class Finding:
    code: str
    doc: str
    line: int
    target: str
    detail: str


@dataclass(frozen=True)
class CliSurface:
    script: str
    subcommands: frozenset[str]
    flags: frozenset[str]
    has_subparsers: bool
    uses_unittest: bool


def _is_symlink_or_reparse(path: Path) -> bool:
    st = path.lstat()
    if stat.S_ISLNK(st.st_mode):
        return True
    attrs = getattr(st, "st_file_attributes", 0)
    reparse_flag = getattr(stat, "FILE_ATTRIBUTE_REPARSE_POINT", 0)
    return bool(reparse_flag and (attrs & reparse_flag))


def _is_within_root(target: Path, root: Path) -> bool:
    try:
        target.resolve().relative_to(root.resolve())
        return True
    except ValueError:
        return False


def _has_placeholder(token: str) -> bool:
    return any(p.search(token) for p in _PLACEHOLDER_PATTERNS)


def slugify_heading(heading: str) -> str:
    """Compute GitHub/NovaEngine-compatible heading anchor slug."""
    cleaned = heading.strip().lower()
    cleaned = re.sub(r"\[([^\]]+)\]\([^)]+\)", r"\1", cleaned)
    cleaned = re.sub(r"[`*_~]", "", cleaned)
    cleaned = re.sub(r"[^\w\s-]", "", cleaned, flags=re.UNICODE)
    cleaned = re.sub(r"\s+", "-", cleaned.strip())
    return cleaned


def extract_heading_slugs(markdown_text: str) -> set[str]:
    """Extract all valid heading anchor slugs from a Markdown file (ignoring fences)."""
    slugs: set[str] = set()
    counts: dict[str, int] = {}
    in_fence = False
    fence_char = ""
    fence_len = 0

    for raw_line in markdown_text.splitlines():
        fm = _FENCE_RE.match(raw_line)
        if fm:
            marker = fm.group(1)
            if not in_fence:
                in_fence = True
                fence_char = marker[0]
                fence_len = len(marker)
            elif marker[0] == fence_char and len(marker) >= fence_len:
                in_fence = False
            continue
        if in_fence:
            continue
        hm = _HEADING_RE.match(raw_line)
        if not hm:
            continue
        base = slugify_heading(hm.group(1))
        if not base:
            continue
        idx = counts.get(base, 0)
        slugs.add(base if idx == 0 else f"{base}-{idx}")
        counts[base] = idx + 1
    return slugs


def _resolve_target_docs(
    repo_root: Path, doc_globs: tuple[str, ...]
) -> tuple[list[tuple[str, Path]], list[str]]:
    """Collect target Markdown docs deterministically without following symlinks."""
    seen: dict[str, Path] = {}
    skipped_symlinks: list[str] = []

    for pattern in doc_globs:
        if Path(pattern).is_absolute() or ".." in Path(pattern).parts:
            raise DocCodeSyncError(f"invalid doc glob pattern: {pattern!r}")
        for match in sorted(repo_root.glob(pattern)):
            if not match.exists():
                continue
            rel = match.relative_to(repo_root).as_posix()
            if _is_symlink_or_reparse(match):
                skipped_symlinks.append(rel)
                continue
            if not match.is_file():
                continue
            if not _is_within_root(match, repo_root):
                skipped_symlinks.append(rel)
                continue
            seen[rel] = match

    ordered = sorted(seen.items(), key=lambda kv: kv[0])
    return ordered, sorted(set(skipped_symlinks))


def _build_cmake_package_index(repo_root: Path) -> dict[str, dict[str, Any]]:
    """Index all Nova*Config.cmake.in packages, exported targets, and installed scripts."""
    index: dict[str, dict[str, Any]] = {}
    search_roots = ("cmake", "engine", "tools")

    for top in search_roots:
        base = repo_root / top
        if not base.exists() or _is_symlink_or_reparse(base):
            continue
        for dirpath, dirnames, filenames in os.walk(base, followlinks=False):
            dirnames[:] = sorted(d for d in dirnames if d not in _SKIP_DIR_NAMES)
            current = Path(dirpath)
            for fname in sorted(filenames):
                if not fname.endswith("Config.cmake.in"):
                    continue
                fpath = current / fname
                if _is_symlink_or_reparse(fpath) or not fpath.is_file():
                    continue
                pkg_name = fname[: -len("Config.cmake.in")]
                text = fpath.read_text(encoding="utf-8", errors="replace")
                targets = set(_CMAKE_NOVA_TARGET_RE.findall(text))
                installed_scripts = set(re.findall(r"([A-Za-z0-9_.-]+\.py)\b", text))
                cmakelists = current / "CMakeLists.txt"
                if cmakelists.is_file() and not _is_symlink_or_reparse(cmakelists):
                    cm_text = cmakelists.read_text(encoding="utf-8", errors="replace")
                    targets.update(_CMAKE_NOVA_TARGET_RE.findall(cm_text))
                    installed_scripts.update(re.findall(r"([A-Za-z0-9_.-]+\.py)\b", cm_text))
                entry = index.setdefault(
                    pkg_name, {"configs": [], "targets": set(), "scripts": set()}
                )
                entry["configs"].append(fpath.relative_to(repo_root).as_posix())
                entry["targets"].update(targets)
                entry["scripts"].update(installed_scripts)
    return index


def _build_schema_index(repo_root: Path) -> set[str]:
    """Scan code directories for declared versioned `nova.*.vN` schema IDs."""
    schemas: set[str] = set()
    code_roots = ("engine", "tools", "tests", "scripts", "sdk", "templates", "shells")
    code_exts = frozenset({".py", ".cjs", ".js", ".json", ".hpp", ".h", ".cpp", ".cs", ".mm"})

    for top in code_roots:
        base = repo_root / top
        if not base.exists() or _is_symlink_or_reparse(base):
            continue
        for dirpath, dirnames, filenames in os.walk(base, followlinks=False):
            dirnames[:] = sorted(d for d in dirnames if d not in _SKIP_DIR_NAMES)
            current = Path(dirpath)
            for fname in sorted(filenames):
                fpath = current / fname
                if fpath.suffix.lower() not in code_exts:
                    continue
                if _is_symlink_or_reparse(fpath) or not fpath.is_file():
                    continue
                text = fpath.read_text(encoding="utf-8", errors="replace")
                if "nova." not in text:
                    continue
                schemas.update(_VERSIONED_SCHEMA_RE.findall(text))
    return schemas


def _const_strings_from_iterable(node: ast.AST) -> list[str]:
    """Extract literal strings or function names from tuple/list/set AST nodes."""
    out: list[str] = []
    if isinstance(node, (ast.Tuple, ast.List, ast.Set)):
        for elt in node.elts:
            if isinstance(elt, ast.Constant) and isinstance(elt.value, str):
                out.append(elt.value)
            elif isinstance(elt, ast.Name):
                out.append(elt.id)
    return out


def _extract_python_cli_from_ast(
    script_path: Path,
    repo_root: Path,
    visited: set[Path],
) -> tuple[set[str], set[str], bool, bool]:
    """Statically inspect a Python script's argparse subcommands, flags, and thin wrappers."""
    resolved = script_path.resolve()
    if resolved in visited or not script_path.is_file() or _is_symlink_or_reparse(script_path):
        return set(), set(), False, False
    visited.add(resolved)

    text = script_path.read_text(encoding="utf-8", errors="replace")
    try:
        tree = ast.parse(text, filename=str(script_path))
    except SyntaxError:
        return set(), set(), False, False

    subcommands: set[str] = set()
    flags: set[str] = set()
    has_subparsers = False
    uses_unittest = False

    # Collect top-level / local constant tuple/list assignments for loop resolution.
    seq_vars: dict[str, list[str]] = {}
    for node in ast.walk(tree):
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            vals = _const_strings_from_iterable(node.value)
            if vals:
                seq_vars[node.targets[0].id] = vals

    def _visit_block(body: list[ast.stmt], loop_bindings: dict[str, list[str]]) -> None:
        nonlocal has_subparsers, uses_unittest
        for stmt in body:
            if isinstance(stmt, ast.For) and isinstance(stmt.target, ast.Name):
                iter_vals = _const_strings_from_iterable(stmt.iter)
                if not iter_vals and isinstance(stmt.iter, ast.Name):
                    iter_vals = seq_vars.get(stmt.iter.id, [])
                nested = dict(loop_bindings)
                if iter_vals:
                    nested[stmt.target.id] = iter_vals
                _visit_block(stmt.body, nested)
                _visit_block(stmt.orelse, loop_bindings)
                continue

            for child_attr in ("body", "orelse", "finalbody"):
                child = getattr(stmt, child_attr, None)
                if isinstance(child, list) and not isinstance(stmt, ast.For):
                    _visit_block(child, loop_bindings)
            if isinstance(stmt, ast.Try):
                for handler in stmt.handlers:
                    _visit_block(handler.body, loop_bindings)

            for node in ast.walk(stmt):
                if not isinstance(node, ast.Call):
                    continue
                if isinstance(node.func, ast.Attribute):
                    attr = node.func.attr
                    if attr == "add_subparsers":
                        has_subparsers = True
                    elif attr == "add_parser" and node.args:
                        has_subparsers = True
                        arg0 = node.args[0]
                        if isinstance(arg0, ast.Constant) and isinstance(arg0.value, str):
                            subcommands.add(arg0.value)
                        elif isinstance(arg0, ast.Name) and arg0.id in loop_bindings:
                            subcommands.update(loop_bindings[arg0.id])
                        elif (
                            isinstance(arg0, ast.Attribute)
                            and arg0.attr == "__name__"
                            and isinstance(arg0.value, ast.Name)
                            and arg0.value.id in loop_bindings
                        ):
                            subcommands.update(loop_bindings[arg0.value.id])
                    elif attr == "add_argument":
                        for arg in node.args:
                            if isinstance(arg, ast.Constant) and isinstance(arg.value, str) and arg.value.startswith("-"):
                                flags.add(arg.value)
                            elif isinstance(arg, ast.Name) and arg.id in loop_bindings:
                                for item in loop_bindings[arg.id]:
                                    if item.startswith("-"):
                                        flags.add(item)
                            elif (
                                isinstance(arg, ast.BinOp)
                                and isinstance(arg.op, ast.Add)
                                and isinstance(arg.left, ast.Constant)
                                and isinstance(arg.left.value, str)
                                and arg.left.value.startswith("-")
                                and isinstance(arg.right, ast.Name)
                                and arg.right.id in loop_bindings
                            ):
                                for item in loop_bindings[arg.right.id]:
                                    flags.add(arg.left.value + item)
                            elif isinstance(arg, ast.JoinedStr):
                                # Handle f"--{name}" inside loops
                                if (
                                    len(arg.values) == 2
                                    and isinstance(arg.values[0], ast.Constant)
                                    and isinstance(arg.values[0].value, str)
                                    and arg.values[0].value.startswith("-")
                                    and isinstance(arg.values[1], ast.FormattedValue)
                                    and isinstance(arg.values[1].value, ast.Name)
                                    and arg.values[1].value.id in loop_bindings
                                ):
                                    for item in loop_bindings[arg.values[1].value.id]:
                                        flags.add(arg.values[0].value + item)
                    elif attr == "main" and isinstance(node.func.value, ast.Name) and node.func.value.id == "unittest":
                        uses_unittest = True

    _visit_block(tree.body, {})

    # Follow thin local wrapper imports (e.g. `from nova_builder.platform import main`).
    for node in ast.walk(tree):
        if isinstance(node, ast.ImportFrom) and node.module:
            mod_parts = node.module.split(".")
            for base_dir in (script_path.parent, repo_root):
                candidate = base_dir.joinpath(*mod_parts).with_suffix(".py")
                if candidate.is_file() and _is_within_root(candidate, repo_root):
                    # Follow wrapper modules when script itself defines no argparse parser
                    # or delegates main/CLI parsing to a sibling helper module.
                    if not has_subparsers and not flags and not uses_unittest:
                        s2, f2, hs2, u2 = _extract_python_cli_from_ast(candidate, repo_root, visited)
                        subcommands.update(s2)
                        flags.update(f2)
                        has_subparsers = has_subparsers or hs2
                        uses_unittest = uses_unittest or u2
                    break

    return subcommands, flags, has_subparsers, uses_unittest


def _extract_cjs_cli(script_path: Path, repo_root: Path, visited: set[Path]) -> set[str]:
    """Statically extract CLI `--flags` from Node `.cjs`/`.js` scripts and local requires."""
    resolved = script_path.resolve()
    if resolved in visited or not script_path.is_file() or _is_symlink_or_reparse(script_path):
        return set()
    visited.add(resolved)

    text = script_path.read_text(encoding="utf-8", errors="replace")
    flags: set[str] = set()

    # 1. Extract Node util.parseArgs({ options: { ... } }) keys.
    for match in re.finditer(r"options\s*:\s*\{", text):
        start = match.end()
        depth = 1
        pos = start
        while pos < len(text) and depth > 0:
            ch = text[pos]
            if ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
            pos += 1
        block = text[start : pos - 1]
        # Extract option keys at depth 0 and inside spread maps (...cond ? { ... } : { ... }),
        # while ignoring descriptor properties inside `optName: { type: ..., multiple: ... }`.
        for key_match in re.finditer(
            r"(?:['\"]([a-zA-Z0-9_-]+)['\"]|\b([a-zA-Z][a-zA-Z0-9_-]*))\s*:",
            block,
        ):
            key = key_match.group(1) or key_match.group(2)
            if key and key not in ("type", "multiple", "default", "short", "strict", "allowPositionals"):
                flags.add(f"--{key}")

    # 2. Extract literal `--flag` tokens used in manual argv parsing.
    for flag in re.findall(r"['\"](--[a-z][a-z0-9-]*)['\"]", text):
        flags.add(flag)

    # 3. Follow local relative require('./...') modules.
    for req in re.findall(r"require\(\s*['\"](\.[^'\"]+)['\"]\s*\)", text):
        candidate = (script_path.parent / req).resolve()
        if not candidate.suffix:
            candidate = candidate.with_suffix(".cjs")
        if candidate.is_file() and _is_within_root(candidate, repo_root):
            flags.update(_extract_cjs_cli(candidate, repo_root, visited))

    return flags


def inspect_cli_surface(script_rel: str, repo_root: Path, cache: dict[str, CliSurface]) -> CliSurface | None:
    """Return cached static CLI surface for a repo-relative Python or CJS script."""
    if script_rel in cache:
        return cache[script_rel]
    script_path = repo_root / script_rel
    if not script_path.is_file() or _is_symlink_or_reparse(script_path):
        return None

    if script_path.suffix == ".py":
        subcmds, flags, has_sub, uses_unittest = _extract_python_cli_from_ast(
            script_path, repo_root, set()
        )
        all_flags = set(flags) | set(_COMMON_HELP_FLAGS)
        if uses_unittest:
            all_flags.update(_UNITTEST_FLAGS)
        surface = CliSurface(
            script=script_rel,
            subcommands=frozenset(subcmds),
            flags=frozenset(all_flags),
            has_subparsers=has_sub,
            uses_unittest=uses_unittest,
        )
    elif script_path.suffix in (".cjs", ".js"):
        flags = _extract_cjs_cli(script_path, repo_root, set())
        all_flags = set(flags) | set(_COMMON_HELP_FLAGS)
        surface = CliSurface(
            script=script_rel,
            subcommands=frozenset(),
            flags=frozenset(all_flags),
            has_subparsers=False,
            uses_unittest=False,
        )
    else:
        return None

    cache[script_rel] = surface
    return surface


def _expand_ps_vars(token: str, ps_vars: dict[str, str]) -> str:
    """Substitute known PowerShell literal variables like $test or $exception."""
    result = token
    for name, value in sorted(ps_vars.items(), key=lambda kv: -len(kv[0])):
        result = re.sub(rf"\${re.escape(name)}(?![A-Za-z0-9_])", value, result)
    return result


def _parse_ps_array_flags(expr: str) -> list[str]:
    """Extract literal `--flag` tokens from a PowerShell `@(...)` array expression."""
    return re.findall(r"['\"](--[a-z][a-z0-9-]*)['\"]", expr)


def _split_command_tokens(rest: str) -> list[str]:
    """Safely tokenize command arguments without failing on PowerShell quotes/backticks."""
    cleaned = rest.strip()
    if not cleaned:
        return []
    # Strip trailing Markdown table pipe or prose comments.
    if "`" in cleaned and "|" in cleaned:
        cleaned = cleaned.split("`", 1)[0]
    try:
        return shlex.split(cleaned, posix=True)
    except ValueError:
        return cleaned.split()


def _validate_strict_json_block(text: str) -> str | None:
    """Parse JSON with duplicate-key and non-finite rejection; return error or None."""
    def _unique(pairs: list[tuple[str, Any]]) -> dict[str, Any]:
        obj: dict[str, Any] = {}
        for k, v in pairs:
            if k in obj:
                raise ValueError(f"duplicate JSON key: {k!r}")
            obj[k] = v
        return obj

    def _reject_const(tok: str) -> Any:
        raise ValueError(f"non-finite JSON constant: {tok}")

    try:
        json.loads(text, object_pairs_hook=_unique, parse_constant=_reject_const)
    except (ValueError, json.JSONDecodeError) as exc:
        return str(exc)
    return None


def _resolve_bare_script(
    bare_name: str,
    doc_path: Path,
    repo_root: Path,
    doc_linked_scripts: dict[str, str],
) -> str | None:
    """Resolve a bare script filename like `verify_mobile.py` via doc links or sibling files."""
    if bare_name in doc_linked_scripts:
        return doc_linked_scripts[bare_name]
    sibling = doc_path.parent / bare_name
    if sibling.is_file() and not _is_symlink_or_reparse(sibling):
        return sibling.relative_to(repo_root).as_posix()
    # Map ci/library/<platform>/README.md -> tests/library/platform/<platform>/<script>
    rel_doc = doc_path.relative_to(repo_root).as_posix()
    if rel_doc.startswith("ci/library/"):
        parts = rel_doc.split("/")
        if len(parts) >= 3:
            candidate = repo_root / "tests" / "library" / "platform" / parts[2] / bare_name
            if candidate.is_file() and not _is_symlink_or_reparse(candidate):
                return candidate.relative_to(repo_root).as_posix()
    return None


def _validate_cli_invocation(
    *,
    doc_rel: str,
    line_no: int,
    script_rel: str,
    rest: str,
    ps_array_flags: dict[str, list[str]],
    repo_root: Path,
    cli_cache: dict[str, CliSurface],
    findings: list[Finding],
    counters: dict[str, int],
) -> None:
    """Validate script existence, subcommand, and `--flags` for a documented CLI call."""
    counters["cli_invocations_checked"] += 1
    script_path = repo_root / script_rel
    if not script_path.is_file() or _is_symlink_or_reparse(script_path):
        findings.append(
            Finding(
                code="missing_cli_script",
                doc=doc_rel,
                line=line_no,
                target=script_rel,
                detail=f"Referenced CLI script does not exist: {script_rel}",
            )
        )
        return

    surface = inspect_cli_surface(script_rel, repo_root, cli_cache)
    if surface is None:
        return

    tokens = _split_command_tokens(rest)
    expanded_flags: list[str] = []
    positional_first: str | None = None

    for idx, tok in enumerate(tokens):
        if tok.startswith("@") and tok[1:] in ps_array_flags:
            expanded_flags.extend(ps_array_flags[tok[1:]])
            continue
        if tok == "..." or tok.startswith("#"):
            break
        if tok.startswith("--"):
            flag = tok.split("=", 1)[0]
            expanded_flags.append(flag)
            continue
        if tok.startswith("-") and len(tok) == 2 and tok[1].isalpha():
            expanded_flags.append(tok)
            continue
        if idx == 0 and not tok.startswith("$") and not _has_placeholder(tok):
            positional_first = tok

    # Subcommand check when script defines subparsers.
    if surface.has_subparsers and positional_first is not None:
        counters["cli_subcommands_checked"] += 1
        if positional_first not in surface.subcommands:
            findings.append(
                Finding(
                    code="unknown_cli_subcommand",
                    doc=doc_rel,
                    line=line_no,
                    target=f"{script_rel} {positional_first}",
                    detail=(
                        f"Subcommand {positional_first!r} not found in {script_rel}; "
                        f"declared subcommands: {sorted(surface.subcommands)}"
                    ),
                )
            )

    # Flag checks (when the script has statically discoverable flags).
    if surface.flags - _COMMON_HELP_FLAGS:
        for flag in expanded_flags:
            counters["cli_flags_checked"] += 1
            if flag not in surface.flags:
                findings.append(
                    Finding(
                        code="unknown_cli_flag",
                        doc=doc_rel,
                        line=line_no,
                        target=f"{script_rel} {flag}",
                        detail=(
                            f"CLI flag {flag!r} not found in {script_rel}; "
                            f"declared flags: {sorted(surface.flags)}"
                        ),
                    )
                )


def scan_doc_code_sync(
    repo_root: Path,
    *,
    doc_globs: tuple[str, ...] = DEFAULT_DOC_GLOBS,
) -> dict[str, Any]:
    """Audit target SPEC-010 docs against live repo code and return structured report."""
    root = Path(repo_root).resolve()
    if not root.exists() or not root.is_dir():
        raise DocCodeSyncError(f"repository root does not exist or is not a directory: {repo_root}")

    target_docs, skipped_symlinks = _resolve_target_docs(root, doc_globs)
    cmake_packages = _build_cmake_package_index(root)
    known_schemas = _build_schema_index(root)
    heading_cache: dict[Path, set[str]] = {}
    cli_cache: dict[str, CliSurface] = {}

    findings: list[Finding] = []
    counters: dict[str, int] = {
        "docs_scanned": len(target_docs),
        "relative_links_checked": 0,
        "anchors_checked": 0,
        "repo_paths_checked": 0,
        "cmake_refs_checked": 0,
        "cli_invocations_checked": 0,
        "cli_subcommands_checked": 0,
        "cli_flags_checked": 0,
        "schemas_checked": 0,
        "json_blocks_checked": 0,
    }

    for doc_rel, doc_path in target_docs:
        text = doc_path.read_text(encoding="utf-8", errors="replace")
        lines = text.splitlines()

        in_fence = False
        fence_char = ""
        fence_len = 0
        fence_lang = ""
        fence_start_line = 0
        fence_lines: list[tuple[int, str]] = []

        # Per-document PowerShell literal variable map and linked script basename map.
        ps_vars: dict[str, str] = {}
        ps_array_flags: dict[str, list[str]] = {}
        doc_linked_scripts: dict[str, str] = {}

        # First pass over non-fenced markdown links to populate doc_linked_scripts and validate links.
        for line_no, raw_line in enumerate(lines, start=1):
            fm = _FENCE_RE.match(raw_line)
            if fm:
                marker = fm.group(1)
                if not in_fence:
                    in_fence = True
                    fence_char = marker[0]
                    fence_len = len(marker)
                elif marker[0] == fence_char and len(marker) >= fence_len:
                    in_fence = False
                continue
            if in_fence:
                continue

            for m in _LINK_RE.finditer(raw_line):
                raw_target = m.group(1).strip()
                if not raw_target or raw_target.startswith(("http://", "https://", "mailto:", "file://")):
                    continue
                counters["relative_links_checked"] += 1
                path_part, has_frag, frag = raw_target.partition("#")
                if path_part:
                    resolved_target = (doc_path.parent / path_part).resolve()
                    if not _is_within_root(resolved_target, root):
                        findings.append(
                            Finding(
                                code="link_escapes_repo",
                                doc=doc_rel,
                                line=line_no,
                                target=raw_target,
                                detail=f"Relative Markdown link escapes repository root: {raw_target}",
                            )
                        )
                        continue
                    if not resolved_target.exists():
                        findings.append(
                            Finding(
                                code="broken_relative_link",
                                doc=doc_rel,
                                line=line_no,
                                target=raw_target,
                                detail=f"Relative Markdown link target does not exist: {raw_target}",
                            )
                        )
                        continue
                    if resolved_target.is_file() and resolved_target.suffix in (".py", ".cjs", ".js"):
                        doc_linked_scripts[resolved_target.name] = resolved_target.relative_to(root).as_posix()
                else:
                    resolved_target = doc_path.resolve()

                if has_frag and frag and resolved_target.is_file() and resolved_target.suffix.lower() == ".md":
                    counters["anchors_checked"] += 1
                    if resolved_target not in heading_cache:
                        heading_cache[resolved_target] = extract_heading_slugs(
                            resolved_target.read_text(encoding="utf-8", errors="replace")
                        )
                    if frag.lower() not in heading_cache[resolved_target]:
                        findings.append(
                            Finding(
                                code="broken_anchor",
                                doc=doc_rel,
                                line=line_no,
                                target=raw_target,
                                detail=f"Heading anchor #{frag} not found in {resolved_target.relative_to(root).as_posix()}",
                            )
                        )

        # Second pass: inspect prose inline code AND fenced code blocks in document order.
        in_fence = False
        fence_char = ""
        fence_len = 0
        fence_lang = ""
        fence_lines = []
        active_array_var: str | None = None
        active_array_buf: list[str] = []

        def _process_fence(lang: str, start_line: int, block: list[tuple[int, str]]) -> None:
            nonlocal active_array_var, active_array_buf
            norm_lang = lang.strip().lower()

            # JSON block validation.
            if norm_lang == "json":
                counters["json_blocks_checked"] += 1
                err = _validate_strict_json_block("\n".join(text_ln for _, text_ln in block))
                if err is not None:
                    findings.append(
                        Finding(
                            code="invalid_json_block",
                            doc=doc_rel,
                            line=start_line,
                            target="json",
                            detail=f"Invalid JSON contract block: {err}",
                        )
                    )
                return

            # CMake package / target validation.
            if norm_lang == "cmake":
                for ln_no, ln in block:
                    for pm in _CMAKE_FIND_PACKAGE_RE.finditer(ln):
                        pkg = pm.group(1)
                        counters["cmake_refs_checked"] += 1
                        if pkg not in cmake_packages:
                            findings.append(
                                Finding(
                                    code="unknown_cmake_package",
                                    doc=doc_rel,
                                    line=ln_no,
                                    target=pkg,
                                    detail=f"CMake package {pkg} has no matching {pkg}Config.cmake.in in repo",
                                )
                            )
                    for tm in _CMAKE_NOVA_TARGET_RE.finditer(ln):
                        tgt = tm.group(1)
                        counters["cmake_refs_checked"] += 1
                        if not any(tgt in info["targets"] for info in cmake_packages.values()):
                            findings.append(
                                Finding(
                                    code="unknown_cmake_target",
                                    doc=doc_rel,
                                    line=ln_no,
                                    target=tgt,
                                    detail=f"CMake target {tgt} is not exported by any Nova*Config.cmake.in",
                                )
                            )
                return

            # Shell / PowerShell / bash / plain command blocks: join backtick continuations.
            joined_cmds: list[tuple[int, str]] = []
            buf_line_no = 0
            buf_parts: list[str] = []
            for ln_no, ln in block:
                stripped = ln.rstrip()
                if stripped.endswith("`"):
                    if not buf_parts:
                        buf_line_no = ln_no
                    buf_parts.append(stripped[:-1].rstrip())
                else:
                    if buf_parts:
                        buf_parts.append(stripped.lstrip())
                        joined_cmds.append((buf_line_no, " ".join(buf_parts)))
                        buf_parts = []
                    else:
                        joined_cmds.append((ln_no, stripped))
            if buf_parts:
                joined_cmds.append((buf_line_no, " ".join(buf_parts)))

            for ln_no, ln in joined_cmds:
                if ln.lstrip().startswith("#") or not ln.strip():
                    continue

                # Track multi-line PowerShell array assignments `@( ... )`
                if active_array_var is not None:
                    active_array_buf.append(ln)
                    if ")" in ln:
                        ps_array_flags[active_array_var] = _parse_ps_array_flags(
                            " ".join(active_array_buf)
                        )
                        active_array_var = None
                        active_array_buf = []
                    continue

                arr_m = _PS_ARRAY_ASSIGN_RE.match(ln)
                if arr_m:
                    var_name = arr_m.group(1)
                    rest_expr = arr_m.group(2)
                    if ")" in rest_expr:
                        ps_array_flags[var_name] = _parse_ps_array_flags(rest_expr)
                    else:
                        active_array_var = var_name
                        active_array_buf = [rest_expr]
                    continue

                var_m = _PS_VAR_ASSIGN_RE.match(ln)
                if var_m:
                    ps_vars[var_m.group(1)] = var_m.group(2)
                    # If the assigned literal is a repo path, check it too!
                    val = var_m.group(2)
                    if any(val.startswith(d + "/") for d in _REPO_TOP_DIRS) and not _has_placeholder(val):
                        counters["repo_paths_checked"] += 1
                        if not (root / val).exists():
                            findings.append(
                                Finding(
                                    code="missing_referenced_path",
                                    doc=doc_rel,
                                    line=ln_no,
                                    target=val,
                                    detail=f"Assigned repo path does not exist: {val}",
                                )
                            )
                    continue

                expanded = _expand_ps_vars(ln, ps_vars)

                # Check cmake -S <dir>
                for cm in _CMAKE_SOURCE_RE.finditer(expanded):
                    src_dir = cm.group(1)
                    if src_dir.startswith("$") or _has_placeholder(src_dir):
                        continue
                    counters["cmake_refs_checked"] += 1
                    candidate = root / src_dir / "CMakeLists.txt"
                    if not candidate.is_file():
                        findings.append(
                            Finding(
                                code="missing_cmake_source_dir",
                                doc=doc_rel,
                                line=ln_no,
                                target=src_dir,
                                detail=f"cmake -S directory missing CMakeLists.txt: {src_dir}",
                            )
                        )

                # Check installed tool paths under $out/tools/share/Nova*/<script>.py
                for im in _INSTALLED_TOOL_RE.finditer(ln):
                    pkg_name, tool_script = im.group(1), im.group(2)
                    counters["cmake_refs_checked"] += 1
                    pkg_info = cmake_packages.get(pkg_name)
                    if pkg_info is None or tool_script not in pkg_info["scripts"]:
                        findings.append(
                            Finding(
                                code="missing_installed_tool_origin",
                                doc=doc_rel,
                                line=ln_no,
                                target=f"{pkg_name}/{tool_script}",
                                detail=(
                                    f"Installed script {tool_script} is not declared by "
                                    f"{pkg_name}Config.cmake.in"
                                ),
                            )
                        )

                # Check expanded repo file paths inside command arguments (e.g. $source/halo.json)
                for pm in _REPO_FILE_RE.finditer(expanded):
                    rel_p = pm.group(1)
                    # Skip paths that were part of an unexpanded $var/tools/share/... reference
                    start_idx = pm.start(1)
                    if start_idx > 0 and expanded[start_idx - 1] in ("/", "\\"):
                        continue
                    if _has_placeholder(rel_p):
                        continue
                    counters["repo_paths_checked"] += 1
                    if not (root / rel_p).exists():
                        findings.append(
                            Finding(
                                code="missing_referenced_path",
                                doc=doc_rel,
                                line=ln_no,
                                target=rel_p,
                                detail=f"Referenced repo file does not exist: {rel_p}",
                            )
                        )

                # Check CLI invocation (python/node)
                cli_m = _CLI_INVOCATION_RE.search(expanded)
                if cli_m:
                    script_tok = cli_m.group("script").strip("'\"")
                    rest = cli_m.group("rest")
                    if not script_tok.startswith("$") and not _has_placeholder(script_tok):
                        script_norm = script_tok.replace("\\", "/")
                        if any(script_norm.startswith(d + "/") for d in _REPO_TOP_DIRS):
                            _validate_cli_invocation(
                                doc_rel=doc_rel,
                                line_no=ln_no,
                                script_rel=script_norm,
                                rest=rest,
                                ps_array_flags=ps_array_flags,
                                repo_root=root,
                                cli_cache=cli_cache,
                                findings=findings,
                                counters=counters,
                            )

                # Check versioned schema IDs in code blocks
                for sm in _VERSIONED_SCHEMA_RE.finditer(expanded):
                    sid = sm.group(0)
                    counters["schemas_checked"] += 1
                    if sid not in known_schemas:
                        findings.append(
                            Finding(
                                code="unknown_schema_id",
                                doc=doc_rel,
                                line=ln_no,
                                target=sid,
                                detail=f"Versioned schema identifier not declared in codebase: {sid}",
                            )
                        )

        for line_no, raw_line in enumerate(lines, start=1):
            fm = _FENCE_RE.match(raw_line)
            if fm:
                marker = fm.group(1)
                if not in_fence:
                    in_fence = True
                    fence_char = marker[0]
                    fence_len = len(marker)
                    fence_lang = fm.group(2)
                    fence_start_line = line_no
                    fence_lines = []
                elif marker[0] == fence_char and len(marker) >= fence_len:
                    _process_fence(fence_lang, fence_start_line, fence_lines)
                    in_fence = False
                    fence_lines = []
                continue

            if in_fence:
                fence_lines.append((line_no, raw_line))
                continue

            # Non-fenced prose line: inspect inline code spans and schema IDs.
            for cm in _INLINE_CODE_RE.finditer(raw_line):
                span = cm.group(1).strip()
                after_span = raw_line[cm.end() : cm.end() + 12]
                before_span = raw_line[max(0, cm.start() - 20) : cm.start()]
                is_optional = any(
                    tok in after_span for tok in ("（需要时）", "(需要时)", "(optional)", "（可选）")
                )
                is_external_sdk_path = bool(
                    re.search(r"\$[A-Za-z_][A-Za-z0-9_]*\s*`?\s*(?:为含|under|in)\s*$", before_span)
                )

                # 1. Inline python/node CLI invocation
                expanded_span = _expand_ps_vars(span, ps_vars)
                cli_m = _CLI_INVOCATION_RE.match(expanded_span)
                if cli_m:
                    script_tok = cli_m.group("script").strip("'\"")
                    rest = cli_m.group("rest")
                    if not script_tok.startswith("$") and not _has_placeholder(script_tok):
                        script_norm = script_tok.replace("\\", "/")
                        if any(script_norm.startswith(d + "/") for d in _REPO_TOP_DIRS):
                            _validate_cli_invocation(
                                doc_rel=doc_rel,
                                line_no=line_no,
                                script_rel=script_norm,
                                rest=rest,
                                ps_array_flags=ps_array_flags,
                                repo_root=root,
                                cli_cache=cli_cache,
                                findings=findings,
                                counters=counters,
                            )
                    continue

                # 2. Inline bare script command (e.g. `verify_mobile.py verify-gate` or `tools/.../nova_platform.py export --target android`)
                bare_m = _BARE_SCRIPT_CMD_RE.match(expanded_span)
                if bare_m and bare_m.group("rest"):
                    script_part = bare_m.group("script")
                    rest_part = bare_m.group("rest")
                    if any(script_part.startswith(d + "/") for d in _REPO_TOP_DIRS):
                        resolved_script = script_part
                    else:
                        resolved_script = _resolve_bare_script(
                            script_part, doc_path, root, doc_linked_scripts
                        )
                    if resolved_script is not None:
                        _validate_cli_invocation(
                            doc_rel=doc_rel,
                            line_no=line_no,
                            script_rel=resolved_script,
                            rest=rest_part,
                            ps_array_flags=ps_array_flags,
                            repo_root=root,
                            cli_cache=cli_cache,
                            findings=findings,
                            counters=counters,
                        )
                    continue

                # 3. Inline CMake find_package / Nova:: target
                if "find_package(" in span:
                    for pm in _CMAKE_FIND_PACKAGE_RE.finditer(span):
                        pkg = pm.group(1)
                        counters["cmake_refs_checked"] += 1
                        if pkg not in cmake_packages:
                            findings.append(
                                Finding(
                                    code="unknown_cmake_package",
                                    doc=doc_rel,
                                    line=line_no,
                                    target=pkg,
                                    detail=f"CMake package {pkg} has no matching {pkg}Config.cmake.in in repo",
                                )
                            )

                # 4. Inline explicit repo path check
                if not is_optional and not is_external_sdk_path:
                    for pm in _REPO_FILE_RE.finditer(span):
                        rel_p = pm.group(1)
                        if _has_placeholder(rel_p):
                            continue
                        counters["repo_paths_checked"] += 1
                        if not (root / rel_p).exists():
                            findings.append(
                                Finding(
                                    code="missing_referenced_path",
                                    doc=doc_rel,
                                    line=line_no,
                                    target=rel_p,
                                    detail=f"Referenced repo file does not exist: {rel_p}",
                                )
                            )

            # Versioned schema IDs anywhere in prose line
            for sm in _VERSIONED_SCHEMA_RE.finditer(raw_line):
                sid = sm.group(0)
                counters["schemas_checked"] += 1
                if sid not in known_schemas:
                    findings.append(
                        Finding(
                            code="unknown_schema_id",
                            doc=doc_rel,
                            line=line_no,
                            target=sid,
                            detail=f"Versioned schema identifier not declared in codebase: {sid}",
                        )
                    )

    # Sort findings deterministically and deduplicate identical entries.
    unique_findings = sorted(
        set(findings), key=lambda f: (f.doc, f.line, f.code, f.target, f.detail)
    )

    finding_counts_by_code: dict[str, int] = {}
    for f in unique_findings:
        finding_counts_by_code[f.code] = finding_counts_by_code.get(f.code, 0) + 1

    payload: dict[str, Any] = {
        "schema": SCHEMA_VERSION,
        "doc_globs": list(doc_globs),
        "scanned_docs": [rel for rel, _ in target_docs],
        "skipped_symlinks": skipped_symlinks,
        "summary": {
            **counters,
            "known_cmake_packages": len(cmake_packages),
            "known_versioned_schemas": len(known_schemas),
            "finding_count": len(unique_findings),
            "finding_counts_by_code": dict(sorted(finding_counts_by_code.items())),
            "ok": len(unique_findings) == 0,
        },
        "findings": [asdict(f) for f in unique_findings],
    }
    canonical = json.dumps(
        payload, sort_keys=True, separators=(",", ":"), ensure_ascii=False
    ).encode("utf-8")
    payload["report_sha256"] = hashlib.sha256(canonical).hexdigest()
    return payload


def format_json(report: dict[str, Any]) -> str:
    return json.dumps(report, indent=2, sort_keys=True, ensure_ascii=False) + "\n"


def format_markdown(report: dict[str, Any]) -> str:
    s = report["summary"]
    lines = [
        "# SPEC-010 Documentation-to-Code Sync Audit",
        "",
        f"- **Schema**: `{report['schema']}`",
        f"- **Report SHA-256**: `{report['report_sha256']}`",
        f"- **Status**: `{'PASS' if s['ok'] else 'FAIL'}` ({s['finding_count']} finding(s))",
        f"- **Docs Scanned**: {s['docs_scanned']}",
        f"- **Checks Executed**: links={s['relative_links_checked']}, "
        f"anchors={s['anchors_checked']}, repo_paths={s['repo_paths_checked']}, "
        f"cmake_refs={s['cmake_refs_checked']}, cli_invocations={s['cli_invocations_checked']}, "
        f"subcommands={s['cli_subcommands_checked']}, flags={s['cli_flags_checked']}, "
        f"schemas={s['schemas_checked']}, json_blocks={s['json_blocks_checked']}",
        "",
        "## Findings",
        "",
    ]
    if not report["findings"]:
        lines.append("- None (all links, paths, CMake packages/targets, schemas, and CLI contracts match live code).")
    else:
        lines.extend([
            "| Doc | Line | Code | Target | Detail |",
            "| --- | ---: | --- | --- | --- |",
        ])
        for item in report["findings"]:
            detail = item["detail"].replace("|", "\\|")
            lines.append(
                f"| `{item['doc']}` | {item['line']} | `{item['code']}` | `{item['target']}` | {detail} |"
            )
    lines.append("")
    return "\n".join(lines)


def format_summary(report: dict[str, Any]) -> str:
    s = report["summary"]
    status = "PASS" if s["ok"] else "FAIL"
    return (
        f"status={status} schema={report['schema']} sha256={report['report_sha256'][:16]} "
        f"docs={s['docs_scanned']} links={s['relative_links_checked']} anchors={s['anchors_checked']} "
        f"paths={s['repo_paths_checked']} cmake={s['cmake_refs_checked']} "
        f"cli={s['cli_invocations_checked']} subcmds={s['cli_subcommands_checked']} "
        f"flags={s['cli_flags_checked']} schemas={s['schemas_checked']} "
        f"json={s['json_blocks_checked']} findings={s['finding_count']}\n"
    )


def default_repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def _write_output(path: Path, content: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Read-only SPEC-010 doc-to-code sync auditor verifying specs/010-library/contracts/*, "
            "ci/library/*/README.md, and tests/library/platform/*/README.md against real scripts, "
            "links, anchors, CMake packages, schemas, and CLI subcommands/flags."
        )
    )
    parser.add_argument(
        "--repo-root",
        type=Path,
        default=default_repo_root(),
        help="Repository root directory to audit (default: auto-detected NovaEngine root).",
    )
    parser.add_argument(
        "--format",
        choices=("summary", "json", "markdown"),
        default="summary",
        help="Output format written to stdout (default: summary).",
    )
    parser.add_argument(
        "--json",
        action="store_true",
        help="Shortcut for --format json.",
    )
    parser.add_argument(
        "--json-out",
        type=Path,
        default=None,
        help="Optional output file path for canonical JSON report.",
    )
    parser.add_argument(
        "--markdown-out",
        type=Path,
        default=None,
        help="Optional output file path for Markdown report.",
    )
    parser.add_argument(
        "--quiet",
        action="store_true",
        help="Suppress stdout output (exit code still indicates pass/fail).",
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
        report = scan_doc_code_sync(args.repo_root)
    except DocCodeSyncError as exc:
        print(f"check_doc_code_sync: error: {exc}", file=sys.stderr)
        return 1

    json_text = format_json(report)
    md_text = format_markdown(report)

    if args.json_out is not None:
        _write_output(args.json_out, json_text)
    if args.markdown_out is not None:
        _write_output(args.markdown_out, md_text)

    if not args.quiet:
        fmt = "json" if args.json else args.format
        if fmt == "json":
            sys.stdout.write(json_text)
        elif fmt == "markdown":
            sys.stdout.write(md_text)
        else:
            sys.stdout.write(format_summary(report))
            for item in report["findings"]:
                sys.stdout.write(
                    f"  [{item['code']}] {item['doc']}:L{item['line']} ({item['target']}) -- {item['detail']}\n"
                )

    return 0 if report["summary"]["ok"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
