"""Runtime2D project locale registration, authoring audit, pseudo-locale, and translator pack tools."""
from __future__ import annotations

import csv
import hashlib
import io
import json
import math
from pathlib import Path
import re
from typing import Any, Iterable, Mapping


FIXED_LOCALES = {"localeZhHans": "zh-Hans", "localeEnUs": "en-US", "localeZhHant": "zh-Hant"}
_TAG = re.compile(r"[a-z]{2,3}(?:-[A-Z][a-z]{3})?(?:-(?:[A-Z]{2}|[0-9]{3}))?")

TRANSLATOR_PACK_SCHEMA_VERSION = 1
TRANSLATOR_PACK_FORMAT = "nova-translator-pack"

_KEY_BYTES_RE = re.compile(rb"[A-Za-z0-9._:\-\x80-\xff]{1,96}")
_IDENT_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_.-]*$")
_RML_DATA_LOC_RE = re.compile(r"""\bdata-loc\s*=\s*(?:"([^"\r\n]+)"|'([^'\r\n]+)')""")
_TR_CALL_RML_RE = re.compile(r"""\btr\s*\(\s*(?:"([^"\r\n]+)"|'([^'\r\n]+)')""")
_TR_CALL_DAS_RE = re.compile(r"""\btr\s*\(\s*"([^"\r\n]+)"\s*(?:,|\))""")

_SKIP_SCAN_DIRS = frozenset({".git", ".hg", ".svn", "__pycache__", "node_modules", "dist", "build"})

_PSEUDO_LATIN_MAP: dict[str, str] = {
    "a": "ä", "b": "ƀ", "c": "ç", "d": "đ", "e": "ë", "f": "ƒ", "g": "ĝ",
    "h": "ĥ", "i": "ï", "j": "ĵ", "k": "ķ", "l": "ļ", "m": "ɱ", "n": "ñ",
    "o": "ö", "p": "þ", "q": "ǫ", "r": "ŕ", "s": "š", "t": "ţ", "u": "ü",
    "v": "ṽ", "w": "ŵ", "x": "ẋ", "y": "ÿ", "z": "ž",
    "A": "Ä", "B": "Ƀ", "C": "Ç", "D": "Đ", "E": "Ë", "F": "Ƒ", "G": "Ĝ",
    "H": "Ĥ", "I": "Ï", "J": "Ĵ", "K": "Ķ", "L": "Ļ", "M": "Ɱ", "N": "Ñ",
    "O": "Ö", "P": "Þ", "Q": "Ǫ", "R": "Ŕ", "S": "Š", "T": "Ţ", "U": "Ü",
    "V": "Ṽ", "W": "Ŵ", "X": "Ẋ", "Y": "Ÿ", "Z": "Ž",
}

_BIDI_RLI = "\u2067"  # Right-to-Left Isolate
_BIDI_LRI = "\u2066"  # Left-to-Right Isolate
_BIDI_PDI = "\u2069"  # Pop Directional Isolate
_BIDI_RLM = "\u200f"  # Right-to-Left Mark

_FORMAT_TYPE_VALUE_KIND: dict[str, str] = {
    "number": "number",
    "plural": "number",
    "selectordinal": "number",
    "date": "date",
    "time": "time",
    "string": "string",
    "select": "string",
}


def locale_assets(assets):
    for key in sorted(assets):
        if key in FIXED_LOCALES:
            yield key, FIXED_LOCALES[key]
        elif key.startswith("locale:"):
            yield key, key[7:]


def validate_locale_graph(tags, initial, edges):
    """Check project tables before path publication. The runtime owns the default graph."""
    names = list(tags)
    if len(names) > 16:
        raise ValueError("locales: at most 16 tables including built-in overrides")
    for tag in [*names, initial]:
        if not isinstance(tag, str) or not _TAG.fullmatch(tag):
            raise ValueError(f"invalid or noncanonical locale tag {tag!r}")
    if len(set(names)) != len(names):
        raise ValueError("duplicate locale table")
    if names and initial not in names:
        raise ValueError(f"runtime2d.initialLocale {initial!r} has no registered table")
    if not isinstance(edges, list):
        raise ValueError("locale fallback edges must be an array")
    children = {tag: [] for tag in names}
    for index, edge in enumerate(edges):
        if (not isinstance(edge, dict) or set(edge) != {"from", "to"}
                or any(not isinstance(tag, str) or tag not in children for tag in edge.values())):
            raise ValueError(f"fallbackEdges[{index}] must reference registered locales")
        source, target = edge["from"], edge["to"]
        if target in children[source]:
            raise ValueError(f"duplicate locale fallback edge {source} -> {target}")
        if len(children[source]) >= 8:
            raise ValueError(f"{source} has more than 8 locale fallback edges")
        children[source].append(target)

    # Memoize both depth and reachability. A diamond must not hide a longer path.
    visiting = set()
    completed = {}

    def visit(tag):
        if tag in visiting:
            raise ValueError(f"locale fallback cycle at {tag}")
        if tag not in completed:
            visiting.add(tag)
            depth, reachable = 0, {tag}
            for target in children[tag]:
                below, via = visit(target)
                depth = max(depth, below + 1)
                reachable.update(via)
            visiting.remove(tag)
            if depth > 8 or len(reachable) > 9:
                raise ValueError(f"locale fallback chain exceeds 9 tables at {tag}")
            completed[tag] = depth, reachable
        return completed[tag]

    for tag in names:
        visit(tag)


def resolve_locale_graph(runtime, tables, graph):
    """Resolve an optional schema-v1 project graph into ordered bootstrap metadata."""
    default = "zh-Hans"
    edges = []
    if "localeFallbacks" in runtime:
        raise ValueError("runtime2d.localeFallbacks is generated. Supply localeFallbackGraphJson instead")
    if "localeFallbackGraphJson" in runtime:
        if not isinstance(graph, dict) or type(graph.get("schemaVersion")) is not int or graph["schemaVersion"] != 1:
            raise ValueError("localeFallbackGraphJson requires schemaVersion 1")
        if graph.get("locales") != tables:
            raise ValueError("localeFallbackGraphJson.locales must match the project locale files")
        default = graph.get("defaultLocale")
        if not isinstance(default, str) or default not in tables:
            raise ValueError("localeFallbackGraphJson.defaultLocale must be registered")
        edges = graph.get("fallbackEdges")
    initial = runtime.get("initialLocale", default)
    validate_locale_graph(tables, initial, edges)
    return {"initialLocale": initial, **({"localeFallbacks": edges} if edges else {})}


# ---------------------------------------------------------------------------
# CSV parsing & canonical serialization
# ---------------------------------------------------------------------------

def _sha256_text(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def parse_locale_csv(
    payload: bytes | str | Path,
    *,
    allow_duplicates: bool = False,
) -> dict[str, dict[str, Any]]:
    """Parse a NovaEngine locale CSV (key,text[,args[,note]]) into ordered entry dicts."""
    if isinstance(payload, Path):
        raw_bytes = payload.read_bytes()
    elif isinstance(payload, bytes):
        raw_bytes = payload
    elif isinstance(payload, str):
        raw_bytes = payload.encode("utf-8")
    else:
        raise TypeError(f"Expected bytes, str, or Path for locale CSV, got {type(payload).__name__}")

    if not raw_bytes or len(raw_bytes) > 16 * 1024 * 1024 or b"\0" in raw_bytes:
        raise ValueError("Locale CSV must be non-empty, NUL-free, and at most 16 MiB")
    try:
        decoded = raw_bytes.decode("utf-8-sig")
    except UnicodeDecodeError as exc:
        raise ValueError(f"Locale CSV is not valid UTF-8 at byte {exc.start}: {exc.reason}") from exc

    entries: dict[str, dict[str, Any]] = {}
    reader = csv.reader(io.StringIO(decoded, newline=None), strict=True)
    first = True
    for row in reader:
        line_no = reader.line_num
        if not row:
            continue
        if not 2 <= len(row) <= 4:
            raise ValueError(f"Expected 2..4 columns in locale CSV on line {line_no}, got {len(row)}")
        is_header = first and row[:2] == ["key", "text"]
        first = False
        if is_header:
            continue
        key = row[0]
        if not _KEY_BYTES_RE.fullmatch(key.encode("utf-8")):
            raise ValueError(f"Invalid locale key {key!r} on line {line_no}")
        if key in entries and not allow_duplicates:
            raise ValueError(f"Duplicate locale key {key!r} on line {line_no}")
        text = row[1]
        args = row[2] if len(row) >= 3 else ""
        note = row[3] if len(row) >= 4 else ""
        entries[key] = {
            "key": key,
            "text": text,
            "args": args,
            "note": note,
            "line": line_no,
        }
    if first:
        raise ValueError("Locale CSV contains no records or header")
    return entries


def _coerce_locale_table(table: Any, *, allow_duplicates: bool = False) -> dict[str, dict[str, Any]]:
    """Normalize CSV bytes/str/Path or key->text/dict mappings into canonical entry dicts."""
    if isinstance(table, (bytes, Path)):
        return parse_locale_csv(table, allow_duplicates=allow_duplicates)
    if isinstance(table, str):
        return parse_locale_csv(table, allow_duplicates=allow_duplicates)
    if isinstance(table, Mapping):
        entries: dict[str, dict[str, Any]] = {}
        for idx, (key, val) in enumerate(table.items(), start=1):
            if not isinstance(key, str):
                raise ValueError(f"Locale key must be str, got {type(key).__name__}")
            if isinstance(val, str):
                entries[key] = {"key": key, "text": val, "args": "", "note": "", "line": idx}
            elif isinstance(val, Mapping):
                text = val.get("text", "")
                if not isinstance(text, str):
                    raise ValueError(f"Locale entry {key!r} 'text' must be str")
                entries[key] = {
                    "key": key,
                    "text": text,
                    "args": str(val.get("args", "") or ""),
                    "note": str(val.get("note", "") or ""),
                    "line": val.get("line", idx),
                }
            else:
                raise ValueError(f"Unsupported locale entry value for {key!r}: {type(val).__name__}")
        return entries
    raise TypeError(f"Unsupported locale table input type: {type(table).__name__}")


def serialize_locale_csv(
    entries: Mapping[str, Any],
    *,
    include_header: bool = True,
    include_metadata_columns: bool | None = None,
) -> str:
    """Serialize locale entries to canonical BOM-free UTF-8 CSV with LF line endings."""
    normalized = _coerce_locale_table(entries)
    if include_metadata_columns is None:
        include_metadata_columns = any(
            bool(e.get("args") or e.get("note")) for e in normalized.values()
        )
    buf = io.StringIO(newline="")
    writer = csv.writer(buf, lineterminator="\n")
    if include_header:
        if include_metadata_columns:
            writer.writerow(["key", "text", "args", "note"])
        else:
            writer.writerow(["key", "text"])
    for key, entry in normalized.items():
        if include_metadata_columns:
            writer.writerow([key, entry["text"], entry.get("args", ""), entry.get("note", "")])
        else:
            writer.writerow([key, entry["text"]])
    return buf.getvalue()


# ---------------------------------------------------------------------------
# Placeholder extraction (ICU MessageFormat subset + simple {name} args)
# ---------------------------------------------------------------------------

def _placeholder_value_kind(fmt_type: str | None) -> str | None:
    if fmt_type is None:
        return None
    low = fmt_type.strip().lower()
    return _FORMAT_TYPE_VALUE_KIND.get(low, low)


def _find_matching_brace(text: str, open_idx: int) -> int:
    """Find the closing '}' matching text[open_idx] == '{', respecting ICU apostrophe quoting."""
    depth = 0
    i = open_idx
    n = len(text)
    in_quote = False
    while i < n:
        ch = text[i]
        if in_quote:
            if ch == "'":
                if i + 1 < n and text[i + 1] == "'":
                    i += 2
                    continue
                in_quote = False
            i += 1
            continue
        if ch == "'" and i + 1 < n:
            nxt = text[i + 1]
            if nxt == "'":
                i += 2
                continue
            if nxt in ("{", "}", "#", "|"):
                in_quote = True
                i += 1
                continue
        if ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    return -1


def _parse_placeholder_body(
    body: str,
    placeholders: dict[str, str | None],
    errors: list[str],
    depth: int = 0,
) -> None:
    if depth > 8:
        errors.append("Placeholder nesting exceeds maximum depth of 8")
        return
    stripped = body.strip()
    if not stripped:
        errors.append("Empty placeholder '{}'")
        return

    # Split up to 2 commas at top level of this placeholder body: name[, type[, rest]]
    parts: list[str] = []
    start = 0
    brace_depth = 0
    in_quote = False
    i = 0
    n = len(body)
    while i < n and len(parts) < 2:
        ch = body[i]
        if in_quote:
            if ch == "'":
                if i + 1 < n and body[i + 1] == "'":
                    i += 2
                    continue
                in_quote = False
            i += 1
            continue
        if ch == "'" and i + 1 < n:
            nxt = body[i + 1]
            if nxt == "'":
                i += 2
                continue
            if nxt in ("{", "}", "#", "|"):
                in_quote = True
                i += 1
                continue
        if ch == "{":
            brace_depth += 1
        elif ch == "}":
            brace_depth = max(0, brace_depth - 1)
        elif ch == "," and brace_depth == 0:
            parts.append(body[start:i])
            start = i + 1
        i += 1
    parts.append(body[start:])

    name = parts[0].strip()
    if not _IDENT_RE.fullmatch(name):
        errors.append(f"Invalid placeholder name {name!r}")
        return

    fmt_type: str | None = None
    if len(parts) >= 2:
        raw_type = parts[1].strip()
        if not raw_type or not _IDENT_RE.fullmatch(raw_type):
            errors.append(f"Invalid format type {raw_type!r} for placeholder {{{name}}}")
            return
        fmt_type = raw_type.lower()

    if name in placeholders:
        existing = placeholders[name]
        if existing is None and fmt_type is not None:
            placeholders[name] = fmt_type
        elif existing is not None and fmt_type is not None:
            if _placeholder_value_kind(existing) != _placeholder_value_kind(fmt_type):
                errors.append(
                    f"Conflicting format types for placeholder {{{name}}}: {existing!r} vs {fmt_type!r}"
                )
    else:
        placeholders[name] = fmt_type

    if fmt_type in ("plural", "selectordinal", "select"):
        if len(parts) < 3 or not parts[2].strip():
            errors.append(f"Placeholder {{{name}, {fmt_type}}} is missing selector branches")
            return
        branches_src = parts[2]
        pos = 0
        blen = len(branches_src)
        seen_other = False
        branch_count = 0
        while pos < blen:
            while pos < blen and branches_src[pos].isspace():
                pos += 1
            if pos >= blen:
                break
            # Optional offset:<int> on plural / selectordinal
            if fmt_type in ("plural", "selectordinal") and branches_src[pos:].startswith("offset:"):
                pos += len("offset:")
                while pos < blen and not branches_src[pos].isspace():
                    pos += 1
                continue
            sel_start = pos
            while pos < blen and not branches_src[pos].isspace() and branches_src[pos] != "{":
                pos += 1
            selector = branches_src[sel_start:pos]
            while pos < blen and branches_src[pos].isspace():
                pos += 1
            if not selector or pos >= blen or branches_src[pos] != "{":
                errors.append(
                    f"Malformed {fmt_type} branch near {branches_src[sel_start:sel_start + 24]!r} in {{{name}}}"
                )
                return
            close_idx = _find_matching_brace(branches_src, pos)
            if close_idx < 0:
                errors.append(f"Unclosed brace in {fmt_type} branch {selector!r} of {{{name}}}")
                return
            branch_count += 1
            if selector == "other":
                seen_other = True
            branch_text = branches_src[pos + 1:close_idx]
            nested = parse_message_placeholders(branch_text, _depth=depth + 1)
            for err in nested["errors"]:
                errors.append(err)
            for nested_name, nested_type in nested["placeholders"].items():
                if nested_name not in placeholders or placeholders[nested_name] is None:
                    placeholders[nested_name] = nested_type
                elif nested_type is not None and _placeholder_value_kind(placeholders[nested_name]) != _placeholder_value_kind(nested_type):
                    errors.append(
                        f"Conflicting format types for nested placeholder {{{nested_name}}}: "
                        f"{placeholders[nested_name]!r} vs {nested_type!r}"
                    )
            pos = close_idx + 1
        if branch_count == 0 or not seen_other:
            errors.append(f"Placeholder {{{name}, {fmt_type}}} is missing mandatory 'other' branch")


def parse_message_placeholders(text: str, *, _depth: int = 0) -> dict[str, Any]:
    """Parse `{placeholder}` tokens and top-level spans from a localization message."""
    placeholders: dict[str, str | None] = {}
    spans: list[tuple[int, int]] = []
    errors: list[str] = []

    i = 0
    n = len(text)
    in_quote = False
    while i < n:
        ch = text[i]
        if in_quote:
            if ch == "'":
                if i + 1 < n and text[i + 1] == "'":
                    i += 2
                    continue
                in_quote = False
            i += 1
            continue
        if ch == "'" and i + 1 < n:
            nxt = text[i + 1]
            if nxt == "'":
                i += 2
                continue
            if nxt in ("{", "}", "#", "|"):
                in_quote = True
                i += 1
                continue
        if ch == "{":
            close_idx = _find_matching_brace(text, i)
            if close_idx < 0:
                errors.append(f"Unclosed '{{' starting at index {i}")
                break
            spans.append((i, close_idx + 1))
            _parse_placeholder_body(text[i + 1:close_idx], placeholders, errors, depth=_depth)
            i = close_idx + 1
            continue
        if ch == "}":
            errors.append(f"Unmatched '}}' at index {i}")
            i += 1
            continue
        i += 1

    return {
        "placeholders": placeholders,
        "spans": spans,
        "errors": errors,
    }


def extract_placeholders(text: str) -> dict[str, str | None]:
    """Extract named `{placeholder}` parameters mapped to optional format types."""
    return parse_message_placeholders(text)["placeholders"]


# ---------------------------------------------------------------------------
# .rml / .das localization key reference scanning
# ---------------------------------------------------------------------------

def _strip_xml_comments_preserve_lines(text: str) -> str:
    def _blank(match: re.Match[str]) -> str:
        return "".join("\n" if c == "\n" else " " for c in match.group(0))

    return re.sub(r"<!--[\s\S]*?-->", _blank, text)


def _strip_das_comments_preserve_lines(text: str) -> str:
    """Strip // and /* ... */ comments from daScript without touching string literals or line numbers."""
    out: list[str] = []
    i = 0
    n = len(text)
    in_str = False
    while i < n:
        ch = text[i]
        if in_str:
            out.append(ch)
            if ch == "\\" and i + 1 < n:
                out.append(text[i + 1])
                i += 2
                continue
            if ch == '"':
                in_str = False
            i += 1
            continue
        if ch == '"':
            in_str = True
            out.append(ch)
            i += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "/":
            out.append("  ")
            i += 2
            while i < n and text[i] != "\n":
                out.append(" ")
                i += 1
            continue
        if ch == "/" and i + 1 < n and text[i + 1] == "*":
            out.append("  ")
            i += 2
            while i < n:
                if text[i] == "*" and i + 1 < n and text[i + 1] == "/":
                    out.append("  ")
                    i += 2
                    break
                out.append("\n" if text[i] == "\n" else " ")
                i += 1
            continue
        out.append(ch)
        i += 1
    return "".join(out)


def scan_locale_references(
    text: str,
    file_path: str,
    *,
    file_kind: str | None = None,
) -> list[dict[str, Any]]:
    """Scan a `.rml` or `.das` source text for explicit `tr("key")` and `data-loc="key"` references."""
    lower = file_path.lower()
    kind = file_kind
    if kind is None:
        if lower.endswith((".rml", ".html", ".xml")):
            kind = "rml"
        elif lower.endswith(".das"):
            kind = "das"
        else:
            kind = "generic"

    if kind == "rml":
        cleaned = _strip_xml_comments_preserve_lines(text)
    elif kind == "das":
        cleaned = _strip_das_comments_preserve_lines(text)
    else:
        cleaned = text

    refs: list[tuple[int, int, str, str]] = []
    if kind in ("rml", "generic"):
        for match in _RML_DATA_LOC_RE.finditer(cleaned):
            key = (match.group(1) or match.group(2) or "").strip()
            if key:
                line = cleaned.count("\n", 0, match.start()) + 1
                refs.append((line, match.start(), key, "data-loc"))
        for match in _TR_CALL_RML_RE.finditer(cleaned):
            key = (match.group(1) or match.group(2) or "").strip()
            if key:
                line = cleaned.count("\n", 0, match.start()) + 1
                refs.append((line, match.start(), key, "tr"))
    elif kind == "das":
        for match in _TR_CALL_DAS_RE.finditer(cleaned):
            key = match.group(1).strip()
            if key:
                line = cleaned.count("\n", 0, match.start()) + 1
                refs.append((line, match.start(), key, "tr"))

    refs.sort(key=lambda item: (item[0], item[1], item[2], item[3]))
    return [
        {"key": key, "file": file_path, "line": line, "kind": ref_kind}
        for line, _col, key, ref_kind in refs
    ]


def scan_project_locale_references(
    project_root: Path | None = None,
    *,
    source_files: Mapping[str, str] | Iterable[str | Path] | None = None,
) -> list[dict[str, Any]]:
    """Scan `.rml` and `.das` project files for explicit localization key references."""
    results: list[dict[str, Any]] = []
    if isinstance(source_files, Mapping):
        for rel_path in sorted(source_files):
            if rel_path.lower().endswith((".rml", ".das")):
                results.extend(scan_locale_references(source_files[rel_path], rel_path))
        return results

    file_pairs: list[tuple[str, Path]] = []
    if source_files is not None:
        for item in source_files:
            p = Path(item)
            if not p.is_absolute() and project_root is not None:
                full = project_root / p
                rel = p.as_posix()
            else:
                full = p
                if project_root is not None:
                    try:
                        rel = full.relative_to(project_root).as_posix()
                    except ValueError:
                        rel = full.as_posix()
                else:
                    rel = full.as_posix()
            if full.is_file() and not full.is_symlink() and rel.lower().endswith((".rml", ".das")):
                file_pairs.append((rel, full))
    elif project_root is not None:
        root = Path(project_root)
        if root.is_dir():
            for path in sorted(root.rglob("*")):
                if path.is_symlink() or not path.is_file():
                    continue
                if any(part in _SKIP_SCAN_DIRS for part in path.relative_to(root).parts[:-1]):
                    continue
                rel = path.relative_to(root).as_posix()
                if rel.lower().endswith((".rml", ".das")):
                    file_pairs.append((rel, path))

    file_pairs.sort(key=lambda item: item[0])
    for rel, full in file_pairs:
        text = full.read_text(encoding="utf-8", errors="replace")
        results.extend(scan_locale_references(text, rel))
    return results


# ---------------------------------------------------------------------------
# Coverage & Placeholder Parity Auditor
# ---------------------------------------------------------------------------

def _compare_placeholder_sets(
    base_parsed: dict[str, Any],
    target_parsed: dict[str, Any],
) -> tuple[list[str], list[str], dict[str, dict[str, str | None]]]:
    base_ph: dict[str, str | None] = base_parsed["placeholders"]
    target_ph: dict[str, str | None] = target_parsed["placeholders"]
    missing = sorted(set(base_ph) - set(target_ph))
    extra = sorted(set(target_ph) - set(base_ph))
    type_mismatches: dict[str, dict[str, str | None]] = {}
    for name in sorted(set(base_ph) & set(target_ph)):
        b_type = base_ph[name]
        t_type = target_ph[name]
        if b_type is not None and t_type is not None:
            if _placeholder_value_kind(b_type) != _placeholder_value_kind(t_type):
                type_mismatches[name] = {"base": b_type, "actual": t_type}
    return missing, extra, type_mismatches


def _select_base_locale(tags: list[str], base_locale: str | None) -> str:
    if not tags:
        raise ValueError("audit_locale_tables requires at least one locale table")
    if base_locale is not None:
        if base_locale not in tags:
            raise ValueError(f"base_locale {base_locale!r} not found in locale tables {tags}")
        return base_locale
    for preferred in ("en", "en-US", "zh-Hans"):
        if preferred in tags:
            return preferred
    return sorted(tags)[0]


def audit_locale_tables(
    tables: Mapping[str, Any],
    *,
    base_locale: str | None = None,
    project_root: Path | None = None,
    source_files: Mapping[str, str] | Iterable[str | Path] | None = None,
) -> dict[str, Any]:
    """Audit locale tables for coverage, untranslated rates, placeholder parity, and .rml/.das key refs."""
    if not isinstance(tables, Mapping):
        raise TypeError("tables must be a mapping of locale tag -> CSV/entries")

    parsed_tables: dict[str, dict[str, dict[str, Any]]] = {}
    for tag, table_data in tables.items():
        parsed_tables[tag] = _coerce_locale_table(table_data)

    selected_base = _select_base_locale(list(parsed_tables.keys()), base_locale)
    base_entries = parsed_tables[selected_base]
    base_keys = set(base_entries.keys())
    base_count = len(base_keys)

    base_placeholders: dict[str, dict[str, Any]] = {}
    placeholder_issues: list[dict[str, Any]] = []

    for key in sorted(base_keys):
        entry = base_entries[key]
        parsed = parse_message_placeholders(entry["text"])
        base_placeholders[key] = parsed
        if parsed["errors"]:
            placeholder_issues.append({
                "locale": selected_base,
                "key": key,
                "line": entry.get("line"),
                "kind": "malformed_placeholder",
                "missing": [],
                "extra": [],
                "typeMismatches": {},
                "syntaxErrors": list(parsed["errors"]),
                "message": (
                    f"Locale '{selected_base}' key '{key}' has malformed placeholder syntax: "
                    + "; ".join(parsed["errors"])
                ),
            })

    locale_stats: dict[str, dict[str, Any]] = {}
    all_known_keys: set[str] = set(base_keys)

    for tag in sorted(parsed_tables):
        entries = parsed_tables[tag]
        all_known_keys.update(entries.keys())
        missing_keys = sorted(base_keys - set(entries.keys()))
        extra_keys = sorted(set(entries.keys()) - base_keys)
        empty_keys: list[str] = []
        same_as_base_keys: list[str] = []
        present_count = 0

        for key in sorted(base_keys):
            if key not in entries:
                continue
            entry = entries[key]
            base_text = base_entries[key]["text"]
            target_text = entry["text"]
            if base_text.strip() and not target_text.strip():
                empty_keys.append(key)
            else:
                present_count += 1
                if tag != selected_base and base_text.strip() and target_text == base_text:
                    same_as_base_keys.append(key)

            if tag != selected_base:
                target_parsed = parse_message_placeholders(target_text)
                if target_parsed["errors"]:
                    placeholder_issues.append({
                        "locale": tag,
                        "key": key,
                        "line": entry.get("line"),
                        "kind": "malformed_placeholder",
                        "missing": [],
                        "extra": [],
                        "typeMismatches": {},
                        "syntaxErrors": list(target_parsed["errors"]),
                        "message": (
                            f"Locale '{tag}' key '{key}' has malformed placeholder syntax: "
                            + "; ".join(target_parsed["errors"])
                        ),
                    })
                elif target_text.strip() or not base_text.strip():
                    missing_ph, extra_ph, type_mismatches = _compare_placeholder_sets(
                        base_placeholders[key], target_parsed
                    )
                    if missing_ph or extra_ph or type_mismatches:
                        if missing_ph and not extra_ph and not type_mismatches:
                            issue_kind = "missing_placeholder"
                        elif extra_ph and not missing_ph and not type_mismatches:
                            issue_kind = "extra_placeholder"
                        elif type_mismatches and not missing_ph and not extra_ph:
                            issue_kind = "type_mismatch"
                        else:
                            issue_kind = "placeholder_mismatch"
                        details_parts: list[str] = []
                        if missing_ph:
                            details_parts.append(f"missing {{{', '.join(missing_ph)}}}")
                        if extra_ph:
                            details_parts.append(f"extra {{{', '.join(extra_ph)}}}")
                        if type_mismatches:
                            tm_str = ", ".join(
                                f"{k} ({v['base']} vs {v['actual']})"
                                for k, v in type_mismatches.items()
                            )
                            details_parts.append(f"type mismatch {tm_str}")
                        placeholder_issues.append({
                            "locale": tag,
                            "key": key,
                            "line": entry.get("line"),
                            "kind": issue_kind,
                            "missing": missing_ph,
                            "extra": extra_ph,
                            "typeMismatches": type_mismatches,
                            "syntaxErrors": [],
                            "message": (
                                f"Locale '{tag}' key '{key}' placeholder mismatch against '{selected_base}': "
                                + "; ".join(details_parts)
                            ),
                        })

        # Also validate placeholder syntax on extension-only keys not in base.
        if tag != selected_base:
            for key in extra_keys:
                entry = entries[key]
                target_parsed = parse_message_placeholders(entry["text"])
                if target_parsed["errors"]:
                    placeholder_issues.append({
                        "locale": tag,
                        "key": key,
                        "line": entry.get("line"),
                        "kind": "malformed_placeholder",
                        "missing": [],
                        "extra": [],
                        "typeMismatches": {},
                        "syntaxErrors": list(target_parsed["errors"]),
                        "message": (
                            f"Locale '{tag}' key '{key}' has malformed placeholder syntax: "
                            + "; ".join(target_parsed["errors"])
                        ),
                    })

        untranslated_keys = sorted(set(missing_keys) | set(empty_keys))
        coverage_rate = round(present_count / base_count, 4) if base_count > 0 else 1.0
        untranslated_rate = round(len(untranslated_keys) / base_count, 4) if base_count > 0 else 0.0
        same_as_base_rate = round(len(same_as_base_keys) / base_count, 4) if base_count > 0 else 0.0

        locale_stats[tag] = {
            "totalKeys": base_count,
            "presentKeys": present_count,
            "missingKeys": missing_keys,
            "emptyKeys": empty_keys,
            "untranslatedKeys": untranslated_keys,
            "sameAsBaseKeys": same_as_base_keys,
            "extraKeys": extra_keys,
            "coverageRate": coverage_rate,
            "untranslatedRate": untranslated_rate,
            "sameAsBaseRate": same_as_base_rate,
        }

    referenced_keys: list[dict[str, Any]] = []
    if project_root is not None or source_files is not None:
        referenced_keys = scan_project_locale_references(
            project_root=project_root,
            source_files=source_files,
        )

    missing_referenced_keys = [
        ref for ref in referenced_keys if ref["key"] not in all_known_keys
    ]

    return {
        "baseLocale": selected_base,
        "baseKeyCount": base_count,
        "locales": locale_stats,
        "placeholderIssues": placeholder_issues,
        "referencedKeys": referenced_keys,
        "missingReferencedKeys": missing_referenced_keys,
        "ok": len(placeholder_issues) == 0 and len(missing_referenced_keys) == 0,
    }


# ---------------------------------------------------------------------------
# Deterministic Pseudo-Localization Generator (docs/localization.md §7.2)
# ---------------------------------------------------------------------------

def _accent_segment(segment: str) -> str:
    """Apply deterministic accented Latin substitution while keeping control chars intact."""
    out: list[str] = []
    i = 0
    n = len(segment)
    while i < n:
        ch = segment[i]
        # Preserve literal escape pairs like \n or \t.
        if ch == "\\" and i + 1 < n and segment[i + 1] in ("n", "r", "t", "\\"):
            out.append(segment[i:i + 2])
            i += 2
            continue
        out.append(_PSEUDO_LATIN_MAP.get(ch, ch))
        i += 1
    return "".join(out)


def generate_pseudo_locale_text(
    text: str,
    *,
    expansion_percent: float = 35.0,
    pseudo_rtl: bool = False,
    wrap_brackets: bool = True,
) -> str:
    """Deterministically pseudo-localize a string without mangling `{placeholder}` tokens."""
    if not isinstance(text, str):
        raise TypeError(f"Expected str for pseudo-localization, got {type(text).__name__}")
    if isinstance(expansion_percent, bool) or not isinstance(expansion_percent, (int, float)):
        raise ValueError("expansion_percent must be a finite non-negative number")
    exp_pct = float(expansion_percent)
    if not math.isfinite(exp_pct) or exp_pct < 0.0:
        raise ValueError(f"expansion_percent must be finite and >= 0, got {expansion_percent!r}")

    if not text:
        return ""

    parsed = parse_message_placeholders(text)
    spans: list[tuple[int, int]] = parsed["spans"]

    parts: list[str] = []
    cursor = 0
    for start, end in spans:
        if start > cursor:
            parts.append(_accent_segment(text[cursor:start]))
        token = text[start:end]
        if pseudo_rtl:
            parts.append(f"{_BIDI_LRI}{token}{_BIDI_PDI}")
        else:
            parts.append(token)
        cursor = end
    if cursor < len(text):
        parts.append(_accent_segment(text[cursor:]))

    body = "".join(parts)

    if exp_pct > 0.0:
        extra_chars = max(1, math.ceil(len(text) * (exp_pct / 100.0)))
        if extra_chars == 1:
            padding = "~"
        else:
            padding = " " + ("~" * (extra_chars - 1))
        body = f"{body}{padding}"

    if wrap_brackets:
        body = f"[{body}]"

    if pseudo_rtl:
        body = f"{_BIDI_RLI}{_BIDI_RLM}{body}{_BIDI_PDI}"

    return body


def generate_pseudo_locale_csv(
    source_csv: bytes | str | Path,
    *,
    expansion_percent: float = 35.0,
    pseudo_rtl: bool = False,
    wrap_brackets: bool = True,
) -> str:
    """Generate a deterministic pseudo-localized CSV from a source locale CSV."""
    entries = parse_locale_csv(source_csv)
    pseudo_entries: dict[str, dict[str, Any]] = {}
    for key, entry in entries.items():
        pseudo_entries[key] = {
            "key": key,
            "text": generate_pseudo_locale_text(
                entry["text"],
                expansion_percent=expansion_percent,
                pseudo_rtl=pseudo_rtl,
                wrap_brackets=wrap_brackets,
            ),
            "args": entry.get("args", ""),
            "note": entry.get("note", ""),
        }
    return serialize_locale_csv(pseudo_entries)


# ---------------------------------------------------------------------------
# Translator Pack Export / Import with Conflict Detection (docs/localization.md §7.1)
# ---------------------------------------------------------------------------

def export_translator_pack_json(
    base_table: bytes | str | Path | Mapping[str, Any],
    target_table: bytes | str | Path | Mapping[str, Any] | None = None,
    *,
    base_locale: str = "en",
    target_locale: str = "zh-CN",
    only_untranslated: bool = False,
) -> str:
    """Export a deterministic JSON Translator Pack with content hashes for conflict detection."""
    base_entries = _coerce_locale_table(base_table)
    target_entries = _coerce_locale_table(target_table) if target_table is not None else {}

    pack_entries: list[dict[str, Any]] = []
    for key in sorted(base_entries):
        base_entry = base_entries[key]
        source_text = base_entry["text"]
        target_entry = target_entries.get(key)
        target_text = target_entry["text"] if target_entry is not None else ""
        is_translated = bool(target_text.strip()) if source_text.strip() else (target_entry is not None)
        if only_untranslated and is_translated:
            continue
        placeholders = sorted(extract_placeholders(source_text).keys())
        pack_entries.append({
            "key": key,
            "sourceText": source_text,
            "sourceSha256": _sha256_text(source_text),
            "translation": target_text,
            "baseTranslationSha256": _sha256_text(target_text) if target_entry is not None else None,
            "args": base_entry.get("args", ""),
            "placeholders": placeholders,
            "note": base_entry.get("note", ""),
            "status": "translated" if is_translated else "untranslated",
        })

    pack = {
        "schemaVersion": TRANSLATOR_PACK_SCHEMA_VERSION,
        "format": TRANSLATOR_PACK_FORMAT,
        "baseLocale": base_locale,
        "targetLocale": target_locale,
        "entries": pack_entries,
    }
    return json.dumps(pack, ensure_ascii=False, indent=2) + "\n"


def _load_translator_pack(pack_json: bytes | str | Path | Mapping[str, Any]) -> dict[str, Any]:
    if isinstance(pack_json, Path):
        raw = json.loads(pack_json.read_text(encoding="utf-8-sig"))
    elif isinstance(pack_json, bytes):
        raw = json.loads(pack_json.decode("utf-8-sig"))
    elif isinstance(pack_json, str):
        raw = json.loads(pack_json)
    elif isinstance(pack_json, Mapping):
        raw = dict(pack_json)
    else:
        raise TypeError(f"Unsupported translator pack input: {type(pack_json).__name__}")

    if not isinstance(raw, dict):
        raise ValueError("Translator pack root must be a JSON object")
    if type(raw.get("schemaVersion")) is not int or raw["schemaVersion"] != TRANSLATOR_PACK_SCHEMA_VERSION:
        raise ValueError(f"Translator pack requires schemaVersion {TRANSLATOR_PACK_SCHEMA_VERSION}")
    if raw.get("format") != TRANSLATOR_PACK_FORMAT:
        raise ValueError(f"Translator pack requires format {TRANSLATOR_PACK_FORMAT!r}")
    entries = raw.get("entries")
    if not isinstance(entries, list):
        raise ValueError("Translator pack 'entries' must be a list")
    return raw


def import_translator_pack_json(
    pack_json: bytes | str | Path | Mapping[str, Any],
    current_target_table: bytes | str | Path | Mapping[str, Any] | None = None,
    *,
    current_base_table: bytes | str | Path | Mapping[str, Any] | None = None,
    overwrite_conflicts: bool = False,
) -> dict[str, Any]:
    """Import a JSON Translator Pack into a target locale table with modified-since-export conflict detection."""
    pack = _load_translator_pack(pack_json)
    target_entries = _coerce_locale_table(current_target_table) if current_target_table is not None else {}
    base_entries = _coerce_locale_table(current_base_table) if current_base_table is not None else None

    merged: dict[str, dict[str, Any]] = {
        k: dict(v) for k, v in target_entries.items()
    }

    added_keys: list[str] = []
    updated_keys: list[str] = []
    unchanged_keys: list[str] = []
    skipped_keys: list[str] = []
    conflicts: list[dict[str, Any]] = []
    placeholder_issues: list[dict[str, Any]] = []
    seen_pack_keys: set[str] = set()

    for idx, item in enumerate(pack["entries"]):
        if not isinstance(item, dict):
            raise ValueError(f"Translator pack entries[{idx}] must be an object")
        key = item.get("key")
        if not isinstance(key, str) or not _KEY_BYTES_RE.fullmatch(key.encode("utf-8")):
            raise ValueError(f"Translator pack entries[{idx}] has invalid key {key!r}")
        if key in seen_pack_keys:
            raise ValueError(f"Translator pack contains duplicate key {key!r}")
        seen_pack_keys.add(key)

        incoming_text = item.get("translation")
        if not isinstance(incoming_text, str):
            raise ValueError(f"Translator pack entry {key!r} 'translation' must be a string")
        exported_source = item.get("sourceText", "")
        if not isinstance(exported_source, str):
            raise ValueError(f"Translator pack entry {key!r} 'sourceText' must be a string")
        exported_source_sha = item.get("sourceSha256")
        if exported_source_sha is None:
            exported_source_sha = _sha256_text(exported_source)
        exported_target_sha = item.get("baseTranslationSha256")
        entry_args = str(item.get("args", "") or "")
        entry_note = str(item.get("note", "") or "")

        cur_target_entry = merged.get(key)
        cur_target_text = cur_target_entry["text"] if cur_target_entry is not None else None
        cur_target_sha = _sha256_text(cur_target_text) if cur_target_text is not None else None

        cur_base_text: str | None = None
        if base_entries is not None and key in base_entries:
            cur_base_text = base_entries[key]["text"]

        # Check source-text drift since export (when live base table is supplied).
        source_drifted = (
            cur_base_text is not None
            and isinstance(exported_source_sha, str)
            and _sha256_text(cur_base_text) != exported_source_sha
        )

        # Check target-text modification since export.
        target_modified = cur_target_sha != exported_target_sha

        # Validate placeholder parity on non-empty incoming translation.
        ref_source = cur_base_text if cur_base_text is not None else exported_source
        if incoming_text.strip():
            src_parsed = parse_message_placeholders(ref_source)
            inc_parsed = parse_message_placeholders(incoming_text)
            if inc_parsed["errors"]:
                placeholder_issues.append({
                    "key": key,
                    "kind": "malformed_placeholder",
                    "missing": [],
                    "extra": [],
                    "typeMismatches": {},
                    "syntaxErrors": list(inc_parsed["errors"]),
                    "message": (
                        f"Incoming translation for '{key}' has malformed placeholder syntax: "
                        + "; ".join(inc_parsed["errors"])
                    ),
                })
            else:
                miss_ph, ext_ph, tm_ph = _compare_placeholder_sets(src_parsed, inc_parsed)
                if miss_ph or ext_ph or tm_ph:
                    placeholder_issues.append({
                        "key": key,
                        "kind": "placeholder_mismatch",
                        "missing": miss_ph,
                        "extra": ext_ph,
                        "typeMismatches": tm_ph,
                        "syntaxErrors": [],
                        "message": (
                            f"Incoming translation for '{key}' has placeholder mismatch "
                            f"(missing={miss_ph}, extra={ext_ph}, typeMismatches={tm_ph})"
                        ),
                    })

        # Unchanged incoming translation (exact match with current target) is not a target conflict,
        # unless source itself drifted while a new/stale translation is being imported.
        if cur_target_text is not None and incoming_text == cur_target_text and not source_drifted:
            unchanged_keys.append(key)
            continue

        # Empty incoming translation when key does not exist yet -> skip without clobbering.
        if cur_target_entry is None and not incoming_text and not source_drifted:
            skipped_keys.append(key)
            continue

        conflict_reasons: list[str] = []
        if target_modified and (cur_target_text != incoming_text):
            conflict_reasons.append("target_modified_since_export")
        if source_drifted:
            conflict_reasons.append("source_modified_since_export")

        if conflict_reasons:
            primary_reason = conflict_reasons[0]
            applied = bool(overwrite_conflicts)
            conflicts.append({
                "key": key,
                "reason": primary_reason,
                "reasons": conflict_reasons,
                "currentText": cur_target_text,
                "incomingText": incoming_text,
                "exportedSourceText": exported_source,
                "currentSourceText": cur_base_text,
                "applied": applied,
                "message": (
                    f"Conflict on key '{key}' ({', '.join(conflict_reasons)}): "
                    + ("overwritten (--overwrite-conflicts)" if applied else "preserved existing target value")
                ),
            })
            if not overwrite_conflicts:
                skipped_keys.append(key)
                continue

        if cur_target_entry is None:
            merged[key] = {
                "key": key,
                "text": incoming_text,
                "args": entry_args,
                "note": entry_note,
            }
            added_keys.append(key)
        else:
            merged[key] = {
                "key": key,
                "text": incoming_text,
                "args": cur_target_entry.get("args", "") or entry_args,
                "note": cur_target_entry.get("note", "") or entry_note,
            }
            updated_keys.append(key)

    merged_csv = serialize_locale_csv(merged)
    return {
        "ok": len(conflicts) == 0,
        "baseLocale": pack.get("baseLocale", ""),
        "targetLocale": pack.get("targetLocale", ""),
        "appliedCount": len(added_keys) + len(updated_keys),
        "addedKeys": added_keys,
        "updatedKeys": updated_keys,
        "unchangedKeys": unchanged_keys,
        "skippedKeys": skipped_keys,
        "conflicts": conflicts,
        "placeholderIssues": placeholder_issues,
        "mergedEntries": merged,
        "mergedCsv": merged_csv,
    }
