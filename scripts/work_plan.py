"""Validate execution units against the existing SPEC registry. No filesystem writes."""
import re
from collections import defaultdict, deque
from graphlib import CycleError, TopologicalSorter
from pathlib import PurePosixPath

MILESTONES = tuple(f"M{i}" for i in range(6))
INDUSTRIAL = tuple("I" + letter for letter in "ABCDEG")
LIBRARY = ("LIB",)
REFACTOR = ("REF",)
GAME = ("PLAY",)
PHASES = MILESTONES + INDUSTRIAL + LIBRARY + REFACTOR + GAME
REVIEWED_PHASES = {
    "LIB": ("TASK-010-", "specs/010-library/"),
    "REF": ("TASK-011-", "specs/011-refactor/"),
    "PLAY": ("TASK-012-", "specs/012-game/"),
}
RESERVED = {"Active", "Blocked", "Review"}
STATES = RESERVED | {"Planned", "Ready", "Done"}
SECTIONS = re.compile(r"^##+ (\d+(?:\.\d+)*)[. ]", re.M)
SECTION_TOKEN = re.compile(r"\d+(?:\.\d+)*")
MODULE = re.compile(r"\[([\w-]+)\]\(\.\./docs/([\w-]+)\.md\) §([\d.,]+)")
TASK_RANGE = re.compile(
    r"(?<![A-Za-z0-9_-])TASK-(\d{3})-(\d\d)(?!\d)(?: 至 (\d\d)(?!\d))?(?:、(\d\d)(?!\d))?(?![A-Za-z0-9_-])"
)
DOMAIN_ID = re.compile(r"(?:0[1-9]|1[0-9]|2[0-6])")


def split(value):
    return [] if value == "-" else value.split(",")


def _safe_posix_path(raw):
    if not isinstance(raw, str) or not raw or raw == "-":
        return None
    if "\\" in raw or any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in raw):
        return None
    p = PurePosixPath(raw.casefold())
    if not p.parts or p.is_absolute() or any(part in ("", ".", "..") for part in p.parts):
        return None
    return p


def contains(parent, path):
    parent_p = _safe_posix_path(parent)
    path_p = _safe_posix_path(path)
    if parent_p is None or path_p is None:
        return False
    return path_p.is_relative_to(parent_p)


def overlaps(left, right):
    return any(contains(a, b) or contains(b, a) for a in split(left) for b in split(right))


def _prose_text(body):
    """Strip fenced markdown code blocks so example headings never affect section checks."""
    if not isinstance(body, str):
        return ""
    fence = None
    lines = []
    for line in body.splitlines():
        marker = line.lstrip()[:3]
        if marker in ("```", "~~~"):
            if fence in (None, marker):
                fence = None if fence else marker
        elif not fence:
            lines.append(line)
    return "\n".join(lines)


def _split_prereqs(value, loc, key, errors):
    """Parse a comma-separated prerequisite field, rejecting empty, whitespace, or duplicate tokens."""
    if value == "-":
        return []
    tokens = value.split(",")
    seen = set()
    result = []
    for tok in tokens:
        if not tok or tok != tok.strip() or any(ch.isspace() for ch in tok):
            errors.append(f"{loc}: malformed prerequisite list for {key}: {value!r}")
            continue
        if tok in seen:
            errors.append(f"{loc}: duplicate prerequisite {tok} for {key}")
            continue
        seen.add(tok)
        result.append(tok)
    return result


def _find_canonical_cycles(deps):
    """Deterministically find one canonical cycle per cyclic SCC (handles self-loops & multiple cycles)."""
    nodes = sorted(set(deps.keys()) | {req for reqs in deps.values() for req in reqs})
    adj = {n: sorted(set(deps.get(n, ()))) for n in nodes}

    index_counter = 0
    indices = {}
    lowlink = {}
    stack = []
    on_stack = set()
    sccs = []

    # Iterative Tarjan's SCC algorithm to avoid recursion limits on deep dependency graphs.
    for start in nodes:
        if start in indices:
            continue
        call_stack = [(start, 0)]
        indices[start] = lowlink[start] = index_counter
        index_counter += 1
        stack.append(start)
        on_stack.add(start)

        while call_stack:
            v, ni = call_stack[-1]
            neighbors = adj[v]
            if ni < len(neighbors):
                call_stack[-1] = (v, ni + 1)
                w = neighbors[ni]
                if w not in indices:
                    indices[w] = lowlink[w] = index_counter
                    index_counter += 1
                    stack.append(w)
                    on_stack.add(w)
                    call_stack.append((w, 0))
                elif w in on_stack:
                    if indices[w] < lowlink[v]:
                        lowlink[v] = indices[w]
            else:
                call_stack.pop()
                if call_stack:
                    parent = call_stack[-1][0]
                    if lowlink[v] < lowlink[parent]:
                        lowlink[parent] = lowlink[v]
                if lowlink[v] == indices[v]:
                    comp = []
                    while True:
                        w = stack.pop()
                        on_stack.remove(w)
                        comp.append(w)
                        if w == v:
                            break
                    sccs.append(sorted(comp))

    cycles = []
    for comp in sorted(sccs, key=lambda c: c[0]):
        comp_set = set(comp)
        root = comp[0]
        if len(comp) == 1:
            if root in adj[root]:
                cycles.append([root, root])
            continue
        # Shortest deterministic directed cycle from root back to root inside this SCC.
        queue = deque([(root, [root])])
        visited = set()
        found = None
        while queue and found is None:
            curr, path = queue.popleft()
            for nxt in adj[curr]:
                if nxt not in comp_set:
                    continue
                if nxt == root:
                    found = path + [root]
                    break
                if nxt not in visited:
                    visited.add(nxt)
                    queue.append((nxt, path + [nxt]))
        if found is not None:
            cycles.append(found)
    return cycles


def _parallel_scopes(docs, name, rows, groups, check_scopes, errors):
    """Allow a work table to narrow sibling paths without renaming existing units."""
    if not re.search(r"^\|\s*分端子范围\s*\|", _prose_text(docs.get(name, "")), re.M):
        return {}
    paths_by_unit = {}
    siblings = defaultdict(list)
    for loc, (paths, key) in rows(docs, name, "分端子范围", 2, errors):
        group = groups.get(key.partition("-")[0])
        if key in paths_by_unit or not group or not split(paths):
            errors.append(f"{loc}: invalid or duplicate parallel unit {key}")
            continue
        for path in split(paths):
            if not any(contains(root, path) for root in split(group["paths"])):
                errors.append(f"{loc}: outside {key} group scope: {path}")
        paths_by_unit[key] = paths
        siblings[group["parent"]].append((key, "Active", paths, loc))
    # Disjoint groups from one package may run simultaneously. Different packages
    # still use their complete candidate scopes for the duration of a reservation.
    for entries in siblings.values():
        check_scopes(entries, errors)
    return paths_by_unit


def _check_reviewed_evidence(docs, rows, packages, units, phases, errors):
    """Check package report links and require independent review on completion."""
    tables = {}
    for key, item in (*packages.items(), *units.items()):
        parent = item.get("parent", key)
        phase = phases.get(parent)
        report_states = ("Review", "Blocked", "Done") if phase == "PLAY" else ("Done",)
        if phase not in REVIEWED_PHASES or item["status"] not in report_states:
            continue
        report = f"evidence/{parent}.md"
        links = re.findall(r"\[[^]]+\]\(([^)#]+)(?:#[^)]*)?\)", item["proof"])
        if report not in links:
            errors.append(f"{item['source']}: {key} needs a current {phase} report {report}")
            continue
        if item["status"] != "Done":
            continue
        if report not in tables:
            tables[report] = {}
            folder = REVIEWED_PHASES[phase][1]
            for loc, row in rows(docs, folder + report, "复核对象", 7, errors):
                if row[0] in tables[report]:
                    errors.append(f"{loc}: duplicate {phase} review for {row[0]}")
                tables[report][row[0]] = row
        record = tables[report].get(key)
        if (not record or record[1] != item.get("test") or record[-1] != "通过"
                or any(value in {"-", "待补", "未测", "待复核"} for value in record[2:6])
                or record[5] == item["owner"]):
            errors.append(f"{item['source']}: missing or invalid independent {phase} review for {key}")


def _check_platform_handoffs(packages, units, deps, errors):
    """Start each delivery against its own probe. Keep approval of the whole matrix separate."""
    probes, delivery, audit = "TASK-010-07", "TASK-010-13", "TASK-010-14"
    if delivery not in packages:
        return
    if set(deps[delivery]) != {"TASK-010-06", "TASK-010-10", "TASK-010-12"}:
        errors.append(f"{delivery}: expected common prerequisites 06, 10 and 12 only")
    # The device/language mapping cannot be inferred from the numeric suffix.
    # In particular, a desktop probe cannot authorize the mobile browser row.
    targets = {"LBSHIP-01": "LBPORT-01", "LBSHIP-02": "LBPORT-03", "LBSHIP-03": "LBPORT-05",
               "LBSHIP-04": "LBPORT-04", "LBSHIP-05": "LBPORT-02"}
    for key, probe in targets.items():
        expected = set(deps[delivery]) | {probe}
        if key == "LBSHIP-05":
            expected.add("LBSHIP-03")
        if (units.get(key, {}).get("parent") != delivery or units.get(probe, {}).get("parent") != probes
                or set(deps.get(key, ())) != expected):
            errors.append(f"{key}: requires its platform probe {probe}")
    if "LBSHIP-03" not in deps.get("LBSHIP-05", ()):
        errors.append("LBSHIP-05: requires the same Web delivery as LBSHIP-03")
    if packages[delivery]["status"] == "Done" and packages.get(probes, {}).get("status") != "Done":
        errors.append(f"{delivery}: cannot close before independent package review of {probes}")
    if audit in packages and not {probes, delivery}.issubset(deps[audit]):
        errors.append(f"{audit}: requires both {probes} and {delivery}")


def build(docs, rows, check_scopes, errors):
    packages, scenarios, units, groups = {}, {}, {}, {}
    children, deps = defaultdict(list), {}
    phases, covered, scopes, devices = {}, set(), [], {}
    counts = defaultdict(int)
    seen_tests = set()
    folders = sorted({
        re.match(r"^(specs/\d+-.+/)", p)[1]
        for p in docs
        if re.fullmatch(r"specs/\d+-.+/(?:spec|tasks|work)\.md", p)
    })
    for prefix in folders:
        spec_num = prefix.split("/")[1].split("-")[0]
        for task_prefix, folder in REVIEWED_PHASES.values():
            if f"TASK-{spec_num}-" == task_prefix and prefix != folder:
                errors.append(f"{prefix}: expected specification folder {folder}")
        fr_pat = re.compile(rf"FR-{re.escape(spec_num)}-\d{{2}}")
        task_pat = re.compile(rf"TASK-{re.escape(spec_num)}-\d{{2}}")
        for loc, fields in rows(docs, prefix+"spec.md", "需求项", 8, errors):
            fr, product, _, experiment, test, *scenario = fields
            if not fr_pat.fullmatch(fr) or fr in scenarios:
                errors.append(f"{loc}: invalid or duplicate requirement {fr}")
                continue
            if test in seen_tests:
                errors.append(f"{loc}: duplicate test {test}")
            seen_tests.add(test)
            scenarios[fr] = dict(product=product, experiment=experiment, test=test,
                                 scenario=" → ".join(scenario))
        for loc, fields in rows(docs, prefix+"tasks.md", "任务", 8, errors):
            key, fr, before, role, scope, status, owner, proof = fields
            if not task_pat.fullmatch(key) or key in packages:
                errors.append(f"{loc}: invalid or duplicate package {key}")
                continue
            if fr not in scenarios:
                errors.append(f"{loc}: unknown requirement {fr} for {key}")
            if status not in STATES:
                errors.append(f"{loc}: invalid state {status} for {key}")
            packages[key] = dict(fr=fr, role=role, scope=scope, status=status, owner=owner,
                                 proof=proof, source=loc, **scenarios.get(fr, {}))
            deps[key] = _split_prereqs(before, loc, key, errors)

    for loc, fields in rows(docs, "specs/coverage.md", "功能组", 7, errors):
        code, phase, parent, title, ref, paths, count = fields
        if (code in groups or not re.fullmatch("[A-Z][A-Z0-9]*", code)
                or phase not in PHASES or parent not in packages
                or not re.fullmatch("[1-9][0-9]?", count)):
            errors.append(f"{loc}: invalid or duplicate group {code} / {parent}")
            continue
        if phases.setdefault(parent, phase) != phase:
            errors.append(f"{loc}: split parent {parent} across phases")
        for part in ref.split(" / "):
            m = MODULE.fullmatch(part)
            if not m or m[1] != m[2]:
                errors.append(f"{loc}: invalid module {part}")
                continue
            name = f"docs/{m[1]}.md"
            headings = SECTIONS.findall(_prose_text(docs.get(name, "")))
            for section in m[3].split(","):
                if not SECTION_TOKEN.fullmatch(section) or section not in headings:
                    errors.append(f"{loc}: missing section {name} §{section}")
                else:
                    covered.add((name, section.split(".")[0]))
        scopes.append((code, "Planned", paths, loc))
        path_list = split(paths)
        if not path_list:
            errors.append(f"{loc}: outside {parent} scope: {paths}")
        for path in path_list:
            if not any(contains(p, path) for p in split(packages[parent]["scope"])):
                errors.append(f"{loc}: outside {parent} scope: {path}")
        groups[code] = dict(group=code, phase=phase, parent=parent, module=title,
                            design=ref, paths=paths, count=int(count))

    # Treat a new top-level subsystem chapter as an explicit planning decision.
    for name, body in sorted(docs.items()):
        if (re.fullmatch(r"docs/[a-z][a-z0-9-]*\.md", name)
                and name not in {"docs/architecture.md", "docs/design-review.md", "docs/roadmap.md"}):
            for sec in re.findall(r"^## (\d+)\. ", _prose_text(body), re.M):
                if (name, sec) not in covered:
                    errors.append(f"unmapped chapter {name} §{sec}")

    for prefix in folders:
        name = prefix+"work.md"
        parallel = _parallel_scopes(docs, name, rows, groups, check_scopes, errors)
        for loc, fields in rows(docs, name, "子项", 10, errors):
            key, title, before, normal, fault, size, resource, status, owner, proof = fields
            code = key.split("-")[0]
            g = groups.get(code)
            if not g or key in units or not re.fullmatch("[A-Z][A-Z0-9]*-(?:0[1-9]|[1-9][0-9])", key):
                errors.append(f"{loc}: unknown or duplicate unit {key}")
                continue
            if key in parallel:
                g = dict(g, paths=parallel.pop(key))
            phase, parent = g["phase"], g["parent"]
            if phase in REVIEWED_PHASES:
                task_prefix, folder = REVIEWED_PHASES[phase]
                valid = parent.startswith(task_prefix) and prefix == folder
            elif any(parent.startswith(task_prefix) or prefix == folder
                     for task_prefix, folder in REVIEWED_PHASES.values()):
                valid = False
            elif phase in INDUSTRIAL:
                valid = name == "specs/009-industrial/work.md" and parent.startswith("TASK-009-")
            else:
                valid = name.endswith("-" + phase.lower() + "/work.md")
            if not valid:
                errors.append(f"{loc}: wrong execution phase {key}")
            p = packages[parent]
            children[parent].append(key)
            counts[code] += 1
            unit_before = _split_prereqs(before, loc, key, errors)
            deps[key] = list(dict.fromkeys(unit_before+deps[parent]))
            if (size not in {"1", "2", "3"} or "-" in (title, normal, fault, g["module"])
                    or normal == fault or p["role"] == "-"):
                errors.append(f"{loc}: incomplete acceptance or estimate {key}")
            inherited = status == "随包"
            if inherited:
                if parent not in {"TASK-001-00", "TASK-001-09"} or owner != "-" or proof != "-":
                    errors.append(f"{loc}: invalid inherited status {key}")
                status, owner, proof = p["status"], p["owner"], p["proof"]
            if status not in STATES or (status in RESERVED | {"Done"} and owner == "-"):
                errors.append(f"{loc}: invalid state or missing owner {key}")
            if status in {"Review", "Blocked", "Done"} and not re.search(r"\[[^]]+\]\([^)]+\)", proof):
                errors.append(f"{loc}: missing evidence {key}")
            if status in RESERVED and not inherited:
                if phase in REVIEWED_PHASES and status == "Active" and p["status"] in {"Blocked", "Review"}:
                    errors.append(f"{loc}: active {phase} unit {key} under paused parent {parent}")
                if p["status"] not in RESERVED:
                    errors.append(f"{loc}: parent not reserved {parent}")
                scopes.append((key, status, g["paths"], loc))
                if resource != "-":
                    if resource in devices:
                        errors.append(f"{loc}: resource conflict {resource} with {devices[resource]}")
                    devices[resource] = key
            if status != "Done" and p["status"] == "Done":
                errors.append(f"{loc}: unfinished child {key} of completed {parent}")
            phases[key] = g["phase"]
            units[key] = dict(**g, id=key, title=title, normal=normal, fault=fault, size=size,
                              resource=resource, status=status, owner=owner, proof=proof,
                              source=loc, deps=deps[key], role=p["role"], fr=p["fr"],
                              test=p.get("test", "-"), experiment=p.get("experiment", "-"))
        for key in sorted(parallel):
            errors.append(f"{name}: parallel scope without execution unit {key}")
    check_scopes(scopes, errors)
    _check_platform_handoffs(packages, units, deps, errors)
    _check_reviewed_evidence(docs, rows, packages, units, phases, errors)
    for parent in sorted(packages):
        if not children[parent]:
            errors.append(f"{parent}: missing execution units")
        packages[parent]["deps"] = deps[parent].copy()
        deps[parent].extend(children[parent])
    for code in sorted(groups):
        g = groups[code]
        for i in range(1, g["count"]+1):
            if f"{code}-{i:02}" not in units:
                errors.append(f"missing child {code}-{i:02}")
        if counts[code] != g["count"]:
            errors.append(f"{code}: child count mismatch")

    # The human-readable index is also the reference for historical moves.
    indexed = {}
    seen_phases = set()
    for loc, fields in rows(docs, "docs/TASKS.md", "阶段", 4, errors):
        phase, total, ids, _ = fields
        match = re.search(r"\[(\w+) ", phase)
        found = []
        range_error = False
        for num, first, end, extra in TASK_RANGE.findall(ids):
            start_i = int(first)
            end_i = int(end) if end else start_i
            if end_i < start_i:
                errors.append(f"{loc}: invalid task range TASK-{num}-{first} 至 {end}")
                range_error = True
                continue
            found += [f"TASK-{num}-{i:02}" for i in range(start_i, end_i+1)]
            if extra:
                found.append(f"TASK-{num}-{extra}")
        if "TASK-" in TASK_RANGE.sub("", ids):
            errors.append(f"{loc}: malformed task reference in {ids}")
            continue
        if range_error:
            continue
        if not match or match[1] not in PHASES or str(len(found)) != total:
            errors.append(f"{loc}: invalid phase total")
            continue
        if match[1] in seen_phases:
            errors.append(f"{loc}: duplicate phase {match[1]}")
            continue
        seen_phases.add(match[1])
        for key in found:
            if key in indexed or phases.get(key) != match[1]:
                errors.append(f"{loc}: wrong phase or duplicate {key}")
            indexed[key] = match[1]
    if indexed.keys() != packages.keys():
        errors.append("phase index disagrees with package registry")
    records = {**packages, **units}
    for key in sorted(deps):
        for req in deps[key]:
            if req not in records:
                errors.append(f"{key}: unknown prerequisite {req}")
            elif (req in phases and key in phases and PHASES.index(phases[req]) > PHASES.index(phases[key])):
                errors.append(f"{key}: later phase prerequisite {req}")
            elif (key in units and units[key]["status"] in {"Ready", "Active", "Review", "Done"}
                  and records[req]["status"] != "Done"):
                errors.append(f"{key}: unfinished prerequisite {req}")
    cycles = _find_canonical_cycles(deps)
    for cycle in cycles:
        errors.append("execution cycle: " + " -> ".join(cycle))
    if not cycles:
        try:
            TopologicalSorter({k: sorted(v) for k, v in sorted(deps.items())}).prepare()
        except CycleError as exc:
            errors.append("execution cycle: " + " -> ".join(exc.args[1]))
    ordered_packages = {k: packages[k] for k in sorted(packages)}
    if errors:
        return [], ordered_packages

    current = min((phases[k] for k, p in ordered_packages.items() if p["status"] != "Done" and phases[k] in MILESTONES), default="-")
    for key, unit in units.items():
        parent = ordered_packages[unit["parent"]]
        status = unit["status"]
        waiting = [d for d in unit["deps"] if records[d]["status"] != "Done"]
        gate = status
        if status in {"Planned", "Ready"}:
            if parent["status"] in {"Blocked", "Review"}:
                gate = "包暂停"
            elif waiting:
                gate = "等前置"
            elif unit["phase"] in MILESTONES and unit["phase"] != current:
                gate = "后续阶段"
            # Other packages reserve their full scope. Siblings only reserve their group paths.
            elif (any(other != unit["parent"] and p["status"] in RESERVED
                      and overlaps(p["scope"], parent["scope"]) for other, p in ordered_packages.items())
                  or any(units[sibling]["status"] in RESERVED
                         and overlaps(units[sibling]["paths"], unit["paths"])
                         for sibling in children[unit["parent"]])):
                gate = "范围占用"
            elif unit["resource"] in devices and unit["resource"] != "-":
                gate = "资源占用"
            elif status == "Planned":
                gate = "待核环境" if unit["resource"] != "-" else "可准备"
        unit.update(waiting=waiting, gate=gate, evidenceMissing=unit["proof"] == "-")
    return list(units.values()), ordered_packages


def readiness(docs, rows, units, errors):
    """Validate the independent engineering assessment, never infer approval from Done."""
    source = "docs/engineering/PRODUCTION_READINESS.md"
    known = {
        u["id"]: u for u in units
        if isinstance(u, dict) and u.get("phase") in INDUSTRIAL and isinstance(u.get("id"), str)
    }
    result, seen = [], set()
    for loc, fields in rows(docs, source, "领域号", 8, errors):
        number, name, level, integration, release, unit, gap, evidence = fields
        if not DOMAIN_ID.fullmatch(number):
            errors.append(f"{loc}: invalid domain {number}")
        if number in seen:
            errors.append(f"{loc}: duplicate domain {number}")
        seen.add(number)
        if not re.fullmatch("L[0-5]", level):
            errors.append(f"{loc}: invalid maturity {level}")
        if integration not in {"未接入", "专项验证", "部分接入", "正式接入"}:
            errors.append(f"{loc}: invalid integration {integration}")
        if level in {"L3", "L4", "L5"} and integration != "正式接入":
            errors.append(f"{loc}: missing formal integration for {level}")
        if release not in {"待验", "阻塞", "就绪", "已验证"}:
            errors.append(f"{loc}: invalid production status {release}")
        if (release == "就绪" and level not in {"L4", "L5"}) or (release == "已验证" and level != "L5"):
            errors.append(f"{loc}: premature production status {release}")
        if release in {"就绪", "已验证"} and known.get(unit, {}).get("status") != "Done":
            errors.append(f"{loc}: unfinished industrial unit {unit}")
        if unit not in known or gap == "-" or not re.search(r"\[[^]]+\]\([^)]+\)", evidence):
            errors.append(f"{loc}: missing industrial unit, check or evidence for {number}")
        # ADR-0020 retains Animation in the registry for validation and traceability.
        # Only active domains contribute to the CLI and HTML readiness summaries.
        if number == "17":
            continue
        result.append(dict(id=number, name=name, level=level, integration=integration, release=release,
                           unit=unit, gap=gap, evidence=evidence))
    if seen | {"17"} != {f"{i:02}" for i in range(1, 27)}:
        errors.append(f"{source}: expected domains 01..16 and 18..26 (archived 17 optional)")
    result.sort(key=lambda row: row["id"])
    return result
