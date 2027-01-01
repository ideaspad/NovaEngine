"""Offline consistency checks for NovaEngine's documentation and task registry."""

import os
import re
import sys
from graphlib import CycleError, TopologicalSorter
from pathlib import Path, PurePosixPath
from urllib.parse import unquote

sys.dont_write_bytecode = True

ROOT = Path(__file__).resolve().parents[1]
LINK = re.compile(r"\[[^\]\n]*\]\(([^)\s]+)\)")
RAW_LINK = re.compile(r"\[[^\]\n]*\]\(([^)\n]*)\)")
FENCE_RE = re.compile(r"^(`{3,}|~{3,})(.*)$")
CPP_FENCE_LANGS = frozenset({"cpp", "c++", "cxx", "cc", "c", "hpp", "h"})
STATES = {"Planned", "Ready", "Active", "Review", "Blocked", "Done"}
RESERVED = {"Active", "Review", "Blocked"}
PARTS = ("spec.md", "research.md", "plan.md", "data-model.md", "contracts/README.md", "tasks.md")
# Source-tree entry points are navigation, not specifications or archived evidence.
GUIDE_ROOTS = ("games", "samples", "tools", "sdk", "framework", "engine", "hosts", "shells",
               "templates", "tests", "probes", "experiments", "ci", "cmake", "scripts")


def _safe_print(text, *, stream=None):
    target = sys.stdout if stream is None else stream
    try:
        print(text, file=target)
    except UnicodeEncodeError:
        encoding = getattr(target, "encoding", None) or "utf-8"
        print(text.encode(encoding, "backslashreplace").decode(encoding), file=target)


def _match_fence(line):
    stripped = line.lstrip(" ")
    if len(line) - len(stripped) > 3:
        return None
    match = FENCE_RE.match(stripped)
    if not match:
        return None
    marker = match.group(1)
    return marker[0], len(marker), match.group(2)


def _scan_markdown(body):
    """Yield prose lines, fenced code blocks, and any unclosed fence line number."""
    prose_lines = []
    code_blocks = []
    fence_ch = None
    fence_len = 0
    fence_start = 0
    fence_lang = ""
    block_start = 0
    block_lines = []

    for number, line in enumerate(body.splitlines(), 1):
        fence = _match_fence(line)
        if fence is not None:
            ch, flen, rest = fence
            if fence_ch is None:
                # CommonMark: backtick info strings cannot contain backticks.
                if ch == "~" or "`" not in rest:
                    fence_ch = ch
                    fence_len = flen
                    fence_start = number
                    info = rest.strip().split()
                    fence_lang = info[0].lower() if info else ""
                    block_start = number + 1
                    block_lines = []
                    continue
            elif ch == fence_ch and flen >= fence_len and not rest.strip():
                code_blocks.append((fence_lang, block_start, "\n".join(block_lines)))
                fence_ch = None
                fence_len = 0
                fence_start = 0
                fence_lang = ""
                block_lines = []
                continue
        if fence_ch is None:
            prose_lines.append((number, line))
        else:
            block_lines.append(line)

    unclosed_line = None
    if fence_ch is not None:
        unclosed_line = fence_start
        # Fail-closed: still expose the unclosed block to ADR-0012 scanning.
        code_blocks.append((fence_lang, block_start, "\n".join(block_lines)))
    return prose_lines, code_blocks, unclosed_line


def prose(body, *, name=None, errors=None):
    prose_lines, _, unclosed_line = _scan_markdown(body)
    if unclosed_line is not None and errors is not None and name is not None:
        errors.append(f"{name}:{unclosed_line}: unclosed fenced code block")
    yield from prose_lines


def check_links(root, docs, errors):
    guide_paths = (p for folder in GUIDE_ROOTS for p in (root / folder).rglob("README.md"))
    guides = _read_markdown(root, guide_paths, errors)
    graph = {}
    for name, body in sorted((docs | guides).items()):
        graph[name] = set()
        for number, line in prose(body, name=name, errors=errors):
            for url in RAW_LINK.findall(line):
                if not url or not url.strip():
                    errors.append(f"{name}:{number}: invalid local link ({url})")
                    continue
                if url.startswith(("https://", "http://", "mailto:", "#")):
                    continue
                if any(ch.isspace() for ch in url) or "\\" in url or re.search(r"[\x00-\x1f\x7f]", url):
                    errors.append(f"{name}:{number}: invalid local link {url}")
                    continue
                raw = unquote(url.split("#")[0])
                if not raw or "\\" in raw or re.search(r"[\x00-\x1f\x7f]", raw):
                    errors.append(f"{name}:{number}: invalid local link {url}")
                    continue
                try:
                    if Path(raw).is_absolute():
                        raise ValueError("absolute path")
                    target = (root / name).parent / raw
                    resolved_rel = target.resolve().relative_to(root).as_posix()
                    relative = Path(os.path.normpath(target)).relative_to(root).as_posix()
                    # Guides may point directly to asset folders, spelled with a final slash.
                    valid = (name in guides and target.is_dir()) if raw.endswith("/") else target.is_file()
                except (ValueError, OSError):
                    relative = ""
                    resolved_rel = ""
                    valid = False
                managed = "/" not in relative or relative.startswith(("docs/", "specs/"))
                if (not relative or not valid or resolved_rel != relative
                        or (managed and raw.lower().endswith(".md") and relative not in docs)):
                    errors.append(f"{name}:{number}: invalid local link {url}")
                elif name in docs:
                    # Only a registry document can make another registry document reachable.
                    graph[name].add(relative)

    pending = ["docs/INDEX.md"]
    reached = set()
    while pending:
        name = pending.pop()
        if name not in reached:
            reached.add(name)
            pending.extend(sorted(graph.get(name, ())))
    for name in sorted(docs.keys() - reached):
        errors.append(f"{name}: unreachable from docs/INDEX.md")


def rows(docs, name, first, count, errors):
    """Read a simple pipe table with a known first header cell."""
    started = False
    found = 0
    for number, line in prose(docs.get(name, "")):
        if not line.startswith("|"):
            if started:
                break
            continue
        loc = f"{name}:{number}"
        stripped = line.rstrip()
        if not stripped.endswith("|"):
            if started or line.strip().strip("|").split("|")[0].strip() == first:
                errors.append(f"{loc}: malformed table row")
                if started:
                    continue
                break
            continue
        cells = [cell.strip() for cell in stripped.strip("|").split("|")]
        if not started:
            if cells[0] == first:
                started = True
                if len(cells) != count or not all(cells):
                    errors.append(f"{loc}: expected {count} nonempty cells")
            continue
        if re.fullmatch(r":?-+:?", cells[0]):
            if len(cells) != count or not all(re.fullmatch(r":?-+:?", cell) for cell in cells):
                errors.append(f"{loc}: malformed table separator")
            continue
        if len(cells) != count or not all(cells):
            errors.append(f"{loc}: expected {count} nonempty cells")
            continue
        found += 1
        yield loc, cells
    if not found:
        errors.append(f"{name}: missing or empty table {first}")


def register(ids, key, pattern, loc, errors):
    if not re.fullmatch(pattern, key):
        errors.append(f"{loc}: invalid ID {key}")
    if key in ids:
        errors.append(f"{loc}: duplicate {key}")
    ids.add(key)


def check_scopes(scopes, errors):
    occupied = []
    for task, state, paths, loc in scopes:
        for raw in paths.split(","):
            path = PurePosixPath(raw.casefold())
            # Match the reservation rules even on hosts that preserve trailing dots.
            if (not path.parts or path.is_absolute() or raw == "-"
                    or any(part == ".git" or part.endswith(".") for part in path.parts)
                    or re.search(r'[\\:*?"<>|\s\x00-\x1f\x7f]', raw)
                    or raw.removesuffix("/") != PurePosixPath(raw).as_posix()):
                errors.append(f"{loc}: invalid scope {raw}")
                continue
            if state not in RESERVED:
                continue
            for owner, other in occupied:
                if task != owner and (path.is_relative_to(other) or other.is_relative_to(path)):
                    errors.append(f"{loc}: overlapping scopes {task} and {owner}: {raw}")
            occupied.append((task, path))


CPP_SUFFIXES = {".h", ".hh", ".hpp", ".hxx", ".c", ".cc", ".cpp", ".cxx", ".ipp",
                ".inl", ".inc", ".tpp", ".mm", ".cppm", ".ixx", ".cuh", ".cu"}
# ADR-0012: ban competing STL facilities, not C++ standard support as a whole.
# Keep this list explicit. <atomic>, <type_traits>, <utility>, <initializer_list>
# and C compatibility headers are legitimate inputs to a Godot Core port.
CPP_HEADERS = set("""
algorithm any array bitset deque execution expected filesystem flat_map flat_set
format forward_list fstream functional generator hive inplace_vector iomanip ios
iosfwd iostream istream iterator list map mdspan memory memory_resource numeric
optional ostream print queue random ranges ratio regex scoped_allocator set
span spanstream sstream stack stacktrace string string_view strstream syncstream
tuple typeindex unordered_map unordered_set valarray variant vector
""".split())
# Also reject explicit uses through transitive includes and qualified aliases.
# A text check cannot prove the origin of an inferred type or expand macros.
STL_NAMES = set("""
array vector deque forward_list list map multimap set multiset unordered_map
unordered_set unordered_multimap unordered_multiset flat_map flat_multimap
flat_set flat_multiset inplace_vector hive queue priority_queue stack bitset
span mdspan pair tuple make_pair make_tuple tie get optional nullopt make_optional
variant visit monostate get_if holds_alternative expected unexpected any any_cast
function move_only_function bind bind_front bind_back mem_fn reference_wrapper
allocator allocator_traits allocator_arg pmr shared_ptr unique_ptr weak_ptr
enable_shared_from_this make_shared make_unique allocate_shared default_delete
make_unique_for_overwrite make_shared_for_overwrite pointer_traits owner_less
scoped_allocator_adaptor memory_resource polymorphic_allocator
bad_optional_access bad_variant_access bad_any_cast bad_function_call
bad_expected_access bad_weak_ptr
ranges views iterator iterator_traits reverse_iterator back_inserter front_inserter
inserter begin end cbegin cend sort stable_sort partial_sort nth_element lower_bound
upper_bound binary_search equal_range find find_if find_if_not for_each
transform copy copy_if fill remove remove_if unique reverse rotate shuffle
count count_if accumulate reduce min max clamp min_element max_element
all_of any_of none_of equal merge hash less greater equal_to
cin cout cerr clog wcin wcout wcerr wclog endl flush ios ios_base streambuf
stringbuf filebuf spanstream ispanstream ospanstream syncstream osyncstream
format format_to formatted_size vformat print println filesystem
regex regex_match regex_search regex_replace smatch cmatch
random_device mt19937 mt19937_64 default_random_engine uniform_int_distribution
uniform_real_distribution valarray stacktrace stacktrace_entry generator ratio
type_index experimental literals string_literals string_view_literals
stoi stol stoll stoul stoull stof stod stold
""".split())
STL_SPELLING = re.compile(
    r"(?:basic_|[wu]|u8|u16|u32)?(?:string(?:_view)?|regex|[io]*f?stream|[io]*stringstream)"
    r"|to_(?:w?string)|[a-z_]*iterator")
INTERNAL_STL_PATH = re.compile(
    r"(?:^|/)(?:bits/(?:stdc\+\+\.h|stl_\w+\.h|(?:basic_string|vector|shared_ptr|unique_ptr|"
    r"alloc\w*|hashtable|unordered_\w+|deque|list|map|set|string\w*)\.(?:h|tcc))|"
    r"ext/(?:hash_map|hash_set|slist|rope)|c\+\+/|__\w+/)")
CPP_TOKEN = re.compile(
    r'//[^\n]*|/\*.*?\*/|R"([^()\s\\]{0,16})\(.*?\)\1"|'
    r'(?:#(?:[ \t]|/\*.*?\*/)*(?:include(?:_next)?|import)\b|\bimport\b)'
    r'(?:[ \t]|/\*.*?\*/)*(?P<path>[<"][^">\n]+[>"])|'
    r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|'
    r'(?P<namespace>\b(?:std|__gnu_cxx|stdext)\b)'
    r'(?:(?:\s|/\*.*?\*/|//[^\n]*\n)*::(?:\s|/\*.*?\*/|//[^\n]*\n)*(?P<symbol>\w+))?',
    re.S | re.M)


def cpp_violations(name, body, start=1):
    # Normalize CRLF/CR and splice continued lines before detecting directives. Preserve physical line numbers.
    body = body.replace("\r\n", "\n").replace("\r", "\n")
    lines = body.splitlines(keepends=True)
    origins = []
    for i, line in enumerate(lines):
        if not i or not lines[i - 1].endswith("\\\n"):
            origins.append(start + i)
    if not origins:
        return
    body = body.replace("\\\n", "")
    for token in CPP_TOKEN.finditer(body):
        if token["path"]:
            path = token["path"][1:-1].strip().replace("\\", "/").lower()
            if path.split("/")[-1] not in CPP_HEADERS and not INTERNAL_STL_PATH.search(path):
                continue
            pos = token.start("path")
        elif token["namespace"]:
            symbol = token["symbol"]
            if (token["namespace"] == "std" and symbol and symbol not in STL_NAMES
                    and not STL_SPELLING.fullmatch(symbol) and not symbol.startswith("__")):
                continue
            pos = token.start()
        else:
            continue
        idx = body.count("\n", 0, pos)
        line = origins[idx] if idx < len(origins) else origins[-1]
        yield f"{name}:{line}: STL forbidden by ADR-0012 ({token.group().strip()})"


def check_cpp(root, docs):
    # Only third_party/<package>/ is reserved for upstream code. A nested
    # third_party, a port, or a project-owned bridge stays in the normal scan.
    for directory, subdirs, files in os.walk(root):
        folder = Path(directory)
        subdirs[:] = [] if folder == root / "third_party" else sorted(d for d in subdirs if d != ".git")
        for filename in sorted(files):
            path = folder / filename
            source = path.with_suffix("") if path.suffix.lower() in {".in", ".tmpl"} else path
            if source.suffix.lower() in CPP_SUFFIXES:
                name = path.relative_to(root).as_posix()
                try:
                    path.resolve().relative_to(root)
                except (ValueError, OSError):
                    yield f"{name}: registry check failed: C++ path escapes repository root"
                    continue
                try:
                    text = path.read_text(encoding="utf-8-sig")
                except (UnicodeError, OSError) as exc:
                    yield f"{name}: registry check failed: unreadable C++ source ({type(exc).__name__})"
                    continue
                yield from cpp_violations(name, text)
    for name in sorted(docs):
        body = docs[name]
        _, blocks, _ = _scan_markdown(body)
        for lang, block_start, block_body in blocks:
            if lang in CPP_FENCE_LANGS:
                yield from cpp_violations(name, block_body, block_start)


def _read_markdown(root, raw_paths, errors):
    paths = sorted(raw_paths, key=lambda p: p.relative_to(root).as_posix())
    docs = {}
    for p in paths:
        rel = p.relative_to(root).as_posix()
        try:
            p.resolve().relative_to(root)
        except (ValueError, OSError):
            errors.append(f"{rel}: registry check failed: markdown path escapes repository root")
            continue
        if not p.is_file():
            errors.append(f"{rel}: registry check failed: markdown path is not a regular file")
            continue
        try:
            docs[rel] = p.read_text(encoding="utf-8-sig")
        except (UnicodeError, OSError) as exc:
            errors.append(f"{rel}: registry check failed: unreadable UTF-8 ({type(exc).__name__})")
    return docs


def check(root, *, board=None):
    root = root.resolve()
    errors = []
    raw_paths = [*root.glob("*.md"), *(root / "docs").rglob("*.md"), *(root / "specs").rglob("*.md")]
    docs = _read_markdown(root, raw_paths, errors)
    for name in ("AGENTS.md", "CLAUDE.md", "README.md", "CHANGELOG.md", "docs/INDEX.md",
                 "docs/CONSTITUTION.md", "docs/TASKS.md", "docs/HANDOFF.md", "specs/README.md"):
        if not docs.get(name, "").strip():
            errors.append(f"{name}: required document missing")
    check_links(root, docs, errors)
    errors.extend(check_cpp(root, docs))

    products, decisions, specs, tests, tasks = set(), set(), set(), set(), set()
    for loc, cells in rows(docs, "docs/product/PRD.md", "需求", 4, errors):
        register(products, cells[0], r"PRD-\d{3}", loc, errors)

    for name, body in sorted(docs.items()):
        match = re.fullmatch(r"docs/adr/(\d{4})-.+\.md", name)
        if not match:
            continue
        num = match[1]
        key = "ADR-" + num
        register(decisions, key, r"ADR-\d{4}", name, errors)
        if not body.startswith("# " + key + " "):
            errors.append(f"{name}: title must start with {key}")
        status = re.findall(r"^状态：(\w+)\s*$", body, re.M)
        if len(status) != 1 or status[0] not in {"Proposed", "Accepted", "Rejected", "Superseded"}:
            errors.append(f"{name}: invalid decision status")
        elif status[0] != "Proposed" and not re.search(r"^决定依据：\S", body, re.M):
            errors.append(f"{name}: missing decision evidence")
        if 1 <= int(num) <= 10 and f"原编号：A{num[-2:]}" not in body:
            errors.append(f"{name}: missing original architecture ID")

    roadmap = docs.get("docs/roadmap.md", "")
    experiments = set(re.findall(r"^\| \*\*(E\d{2}|P0-\d+)\b", roadmap, re.M))
    sections = {"§" + n for n in re.findall(r"^#+ (\d+(?:\.\d+)+) ", roadmap, re.M)}
    reviews = set(re.findall(r"^\| (D\d+) ", docs.get("docs/design-review.md", ""), re.M))
    references = experiments | sections | reviews
    requirements, assigned, used = set(), set(), set()
    dependencies, states, scopes = {}, {}, []
    folders = sorted({s.split("/")[1] for s in docs if s.startswith("specs/") and s.count("/") > 1})
    for folder in folders:
        prefix = "specs/" + folder + "/"
        n = folder.split("-")[0]
        register(specs, "SPEC-" + n, r"SPEC-\d{3}", prefix, errors)
        for part in PARTS:
            if not docs.get(prefix + part, "").strip():
                errors.append(f"{prefix}{part}: missing specification part")
        if not docs.get(prefix + "spec.md", "").startswith(f"# SPEC-{n} "):
            errors.append(f"{prefix}: incorrect spec title")
        for loc, cells in rows(docs, prefix + "spec.md", "需求项", 8, errors):
            fr, prd, adrs, probes, test, *scenario = cells
            register(requirements, fr, rf"FR-{re.escape(n)}-\d{{2}}", loc, errors)
            if "-" in scenario:
                errors.append(f"{loc}: invalid requirement or scenario {fr}")
            register(tests, test, rf"TEST-{re.escape(n)}-\d{{2}}", loc, errors)
            for value, allowed in [(prd, products), (adrs, decisions), (probes, references)]:
                for key in value.split(","):
                    if key not in allowed:
                        errors.append(f"{loc}: unknown reference {key}")
                    used.add(key)
        for loc, cells in rows(docs, prefix + "tasks.md", "任务", 8, errors):
            task, fr, deps, role, paths, state, owner, evidence = cells
            register(tasks, task, rf"TASK-{re.escape(n)}-\d{{2}}", loc, errors)
            if fr not in requirements or not fr.startswith("FR-" + n + "-"):
                errors.append(f"{loc}: unknown requirement {fr}")
            assigned.add(fr)
            dep_list = []
            if deps != "-":
                seen_deps = set()
                for dep in deps.split(","):
                    if not dep or dep != dep.strip() or any(ch.isspace() for ch in dep):
                        errors.append(f"{loc}: malformed dependency list for {task}")
                        continue
                    if dep in seen_deps:
                        errors.append(f"{loc}: duplicate dependency {dep} for {task}")
                        continue
                    seen_deps.add(dep)
                    dep_list.append(dep)
            dependencies[task] = dep_list
            states[task] = state
            if state not in STATES or (state in RESERVED | {"Done"} and owner == "-"):
                errors.append(f"{loc}: invalid state or missing owner for {task}")
            if state in {"Review", "Done", "Blocked"} and not LINK.search(evidence):
                errors.append(f"{loc}: missing evidence link for {task}")
            scopes.append((task, state, paths, loc))

    for fr in sorted(requirements - assigned):
        errors.append(f"{fr}: requirement without task")
    for key in sorted((products | experiments) - used):
        errors.append(f"{key}: missing scenario coverage")
    for i in range(1, 11):
        key = f"ADR-{i:04d}"
        if key not in decisions or key not in used:
            errors.append(f"{key}: missing decision or scenario")
    for task in sorted(dependencies):
        for dep in dependencies[task]:
            if dep not in tasks:
                errors.append(f"{task}: unknown dependency {dep}")
            elif states[task] in {"Ready", "Active", "Review", "Done"} and states[dep] != "Done":
                errors.append(f"{task}: unfinished dependency {dep}")
    try:
        TopologicalSorter({k: sorted(v) for k, v in sorted(dependencies.items())}).prepare()
    except CycleError as exc:
        errors.append("dependency cycle: " + " -> ".join(exc.args[1]))
    check_scopes(scopes, errors)
    extra = ""
    if "specs/coverage.md" in docs or "specs/001-m0/spec.md" in docs:
        from work_plan import build, readiness
        units, packages = build(docs, rows, check_scopes, errors)
        assessment = []
        if not errors and "specs/009-industrial/spec.md" in docs:
            assessment = readiness(docs, rows, units, errors)
        if board is not None and not errors:
            board.update(units=units, packages=packages, readiness=assessment)
        extra = f", {len(units)} execution units"
    errors.sort()
    summary = (f"{len(docs)} documents, {len(products)} PRDs, {len(decisions)} ADRs, "
               f"{len(specs)} specs, {len(requirements)} requirements, {len(tests)} scenarios, "
               f"{len(tasks)} tasks, {len(experiments)} experiments")
    return errors, summary + extra


if __name__ == "__main__":
    issues, totals = check(ROOT)
    for issue in issues:
        _safe_print(issue, stream=sys.stderr)
    _safe_print(("FAILED " if issues else "OK ") + totals)
    sys.exit(bool(issues))
