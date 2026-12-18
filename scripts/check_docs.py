"""Offline consistency checks for NovaEngine's documentation and task registry."""

import os
import re
import sys
from graphlib import CycleError, TopologicalSorter
from pathlib import Path, PurePosixPath
from urllib.parse import unquote

ROOT = Path(__file__).resolve().parents[1]
LINK = re.compile(r"\[[^\]\n]*\]\(([^)\s]+)\)")
STATES = {"Planned", "Ready", "Active", "Review", "Blocked", "Done"}
RESERVED = {"Active", "Review", "Blocked"}
PARTS = ("spec.md", "research.md", "plan.md", "data-model.md", "contracts/README.md", "tasks.md")


def prose(body):
    fence = None
    for number, line in enumerate(body.splitlines(), 1):
        marker = line.lstrip()[:3]
        if marker in ("```", "~~~"):
            if fence in (None, marker):
                fence = None if fence else marker
        elif not fence:
            yield number, line


def check_links(root, docs, errors):
    graph = {}
    for name, body in docs.items():
        graph[name] = set()
        for number, line in prose(body):
            for url in LINK.findall(line):
                if url.startswith(("https://", "http://", "mailto:", "#")):
                    continue
                raw = unquote(url.split("#")[0])
                target = (root / name).parent / raw
                try:
                    target.resolve().relative_to(root)
                    relative = Path(os.path.normpath(target)).relative_to(root).as_posix()
                except (ValueError, OSError):
                    relative = ""
                managed = "/" not in relative or relative.startswith(("docs/", "specs/"))
                if (not relative or Path(raw).is_absolute()
                        or (managed and raw.lower().endswith(".md") and relative not in docs)
                        or not target.is_file()):
                    errors.append(f"{name}:{number}: invalid local link {url}")
                else:
                    graph[name].add(relative)

    pending = ["docs/INDEX.md"]
    reached = set()
    while pending:
        name = pending.pop()
        if name not in reached:
            reached.add(name)
            pending.extend(graph.get(name, ()))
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
        cells = [cell.strip() for cell in line.strip().strip("|").split("|")]
        if not started:
            started = cells[0] == first
            continue
        if re.fullmatch(r":?-+:?", cells[0]):
            continue
        loc = f"{name}:{number}"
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
                    or re.search(r'[\\:*?"<>|\s\x00-\x1f]', raw)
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
make_unique_for_overwrite make_shared_for_overwrite pointer_traits
ranges views iterator iterator_traits reverse_iterator back_inserter inserter
begin end cbegin cend sort stable_sort partial_sort nth_element lower_bound
upper_bound binary_search equal_range find find_if find_if_not for_each
transform copy copy_if fill remove remove_if unique reverse rotate shuffle
count count_if accumulate reduce min max clamp min_element max_element
all_of any_of none_of equal merge hash less greater equal_to
cin cout cerr clog format print println filesystem regex random_device mt19937
""".split())
STL_SPELLING = re.compile(
    r"(?:basic_|[wu]|u8|u16|u32)?(?:string(?:_view)?|regex|[io]*f?stream|[io]*stringstream)"
    r"|to_(?:w?string)|[a-z_]*iterator")
CPP_TOKEN = re.compile(
    r'//[^\n]*|/\*.*?\*/|R"([^()\s\\]{0,16})\(.*?\)\1"|'
    r'(?:#[ \t]*(?:include(?:_next)?|import)\b|\bimport\b)'
    r'(?:[ \t]|/\*.*?\*/)*(?P<path>[<"][^">\n]+[>"])|'
    r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|'
    r'(?P<namespace>\b(?:std|__gnu_cxx|stdext)\b)'
    r'(?:(?:\s|/\*.*?\*/|//[^\n]*\n)*::(?:\s|/\*.*?\*/|//[^\n]*\n)*(?P<symbol>\w+))?',
    re.S | re.M)


def cpp_violations(name, body, start=1):
    # Splice continued lines before detecting directives. Preserve physical line numbers.
    lines = body.splitlines(keepends=True)
    origins = []
    for i, line in enumerate(lines):
        if not i or not lines[i-1].endswith("\\\n"):
            origins.append(start + i)
    body = body.replace("\\\n", "")
    for token in CPP_TOKEN.finditer(body):
        if token["path"]:
            path = token["path"][1:-1].replace("\\", "/").lower()
            if (path.split("/")[-1] not in CPP_HEADERS and
                    not re.search(r"(?:^|/)(?:bits/stdc\+\+\.h|bits/stl_\w+\.h|c\+\+/|__\w+/)", path)):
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
        line = origins[body.count("\n", 0, pos)]
        yield f"{name}:{line}: STL forbidden by ADR-0012 ({token.group().strip()})"


def check_cpp(root, docs):
    # Only third_party/<package>/ is reserved for upstream code. A nested
    # third_party, a port, or a project-owned bridge stays in the normal scan.
    for directory, subdirs, files in os.walk(root):
        folder = Path(directory)
        subdirs[:] = [] if folder == root / "third_party" else sorted(d for d in subdirs if d != ".git")
        for filename in sorted(files):
            path = folder / filename
            source = path.with_suffix("") if path.suffix in {".in", ".tmpl"} else path
            if source.suffix.lower() in CPP_SUFFIXES:
                name = path.relative_to(root).as_posix()
                yield from cpp_violations(name, path.read_text(encoding="utf-8-sig"))
    for name, body in docs.items():
        for block in re.finditer(r"^ *(\x60{3,}|~{3,})[ \t]*(?:cpp|c\+\+|cxx|cc|c|hpp|h)[ \t]*\n"
                                 r"(.*?)^ *\1[ \t]*$", body, re.I | re.M | re.S):
            yield from cpp_violations(name, block[2], body.count("\n", 0, block.start(2)) + 1)


def check(root, *, board=None):
    root = root.resolve()
    errors = []
    paths = [*root.glob("*.md"), *(root / "docs").rglob("*.md"), *(root / "specs").rglob("*.md")]
    docs = {p.relative_to(root).as_posix(): p.read_text(encoding="utf-8-sig") for p in paths}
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
            if not re.fullmatch(rf"FR-{re.escape(n)}-\d{{2}}", fr) or "-" in scenario:
                errors.append(f"{loc}: invalid requirement or scenario {fr}")
            requirements.add(fr)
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
            dependencies[task] = [] if deps == "-" else deps.split(",")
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
    for task, deps in dependencies.items():
        for dep in deps:
            if dep not in tasks:
                errors.append(f"{task}: unknown dependency {dep}")
            elif states[task] in {"Ready", "Active", "Review", "Done"} and states[dep] != "Done":
                errors.append(f"{task}: unfinished dependency {dep}")
    try:
        TopologicalSorter(dependencies).prepare()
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
    summary = (f"{len(docs)} documents, {len(products)} PRDs, {len(decisions)} ADRs, "
               f"{len(specs)} specs, {len(requirements)} requirements, {len(tests)} scenarios, "
               f"{len(tasks)} tasks, {len(experiments)} experiments")
    return errors, summary + extra


if __name__ == "__main__":
    sys.dont_write_bytecode = True
    issues, totals = check(ROOT)
    for issue in issues:
        print(issue, file=sys.stderr)
    print("FAILED" if issues else "OK", totals)
    sys.exit(bool(issues))
