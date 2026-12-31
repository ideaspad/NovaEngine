"""Build a target-specific module closure and its C++ static registration unit.

resolve() is also the Builder entry. Pass project["modules"] as roots, a manifest
containing definitions and optional source-field references as "requires", and
an explicit target ("tool" or "game") and platform. The returned JSON-ready plan
contains only selected providers. No input path is resolved relative to this tool.
"""

import argparse
import json
from pathlib import Path
import re
import sys


# NovaModules is also installed without NovaMetadata. Only the provider
# entry is emitted as a C++20 expression. Module labels remain plain text.
_CPP_KEYWORDS = frozenset("""alignas alignof and and_eq asm auto bitand bitor bool break case catch char char8_t
char16_t char32_t class compl concept const consteval constexpr constinit const_cast continue co_await co_return
co_yield decltype default delete do double dynamic_cast else enum explicit export extern false float for
friend goto if inline int long mutable namespace new noexcept not not_eq nullptr operator or or_eq private
protected public register reinterpret_cast requires return short signed sizeof static static_assert static_cast
struct switch template this thread_local throw true try typedef typeid typename union unsigned using virtual
void volatile wchar_t while xor xor_eq""".split())


def _text(value, pattern, location):
    if not isinstance(value, str) or not re.fullmatch(pattern, value, re.ASCII):
        raise ValueError(f"{location}: invalid value {value!r}")
    return value


def _identifier(value, location):
    return _text(value, r"[A-Za-z]\w*", location)


def _entry(value, location):
    entry = _text(value, r"[A-Za-z]\w*(?:::[A-Za-z]\w*)*", location)
    for part in entry.split("::"):
        if part in _CPP_KEYWORDS or "__" in part:
            raise ValueError(f"{location}: reserved C++ identifier {part!r} in {entry!r}")
    return entry


def _path(value, location):
    return _text(value, r"(?:[A-Za-z0-9_][\w.-]*/)*[A-Za-z0-9_][\w.-]*", location)


def _guid(value, location):
    result = _text(value, r"[A-Fa-f0-9]{16}", location).lower()
    if int(result, 16) == 0:
        raise ValueError(f"{location}: zero TypeGUID")
    return result


def _array(value, location):
    if not isinstance(value, list):
        raise ValueError(f"{location}: expected array")
    return value


def _object(value, location):
    if not isinstance(value, dict):
        raise ValueError(f"{location}: expected object")
    return value


def _names(value, location):
    names = [_identifier(name, location) for name in _array(value, location)]
    if len(set(names)) != len(names):
        raise ValueError(f"{location}: duplicate module in {names}")
    return sorted(names)


def resolve(manifest, roots, target, platform):
    """Validate before emission. Build dependencies do not imply service waits."""
    if target not in ("tool", "game"):
        raise ValueError(f"invalid target {target!r}")
    _identifier(platform, "platform")
    label = f"{platform}/{target}"
    modules = {}
    locations = {}
    _object(manifest, label)
    for index, item in enumerate(_array(manifest.get("definitions"), "definitions")):
        location = f"definitions[{index}]"
        name = _identifier(_object(item, location).get("name"), location)
        if name in modules:
            raise ValueError(f"{label}: duplicate {name} at {locations[name]} and {location}")
        modules[name] = item
        locations[name] = location

    ordered = []
    done = set()
    stack = []
    edges = {}

    # Each frame holds a lazy iterator. Only failures need the complete path.
    # A discovered node is either on the open stack or already in done.
    def path_to(name):
        return " -> ".join([frame[0] for frame in stack] + [name])

    def dependencies(name):
        item = modules[name]
        for scope in ("public", "private", "toolOnly"):
            if scope == "toolOnly" and target != "tool":
                continue
            names = _names(item.get(scope, []), f"{label} {name}.{scope}")
            edges[name][scope] = names
            yield from names

    def push(name):
        if name in done:
            return
        if name in edges:
            raise ValueError(f"{label}: link cycle {path_to(name)}")
        if name not in modules:
            raise ValueError(f"{label}: missing module {path_to(name)}")
        item = modules[name]
        if "platforms" in item and platform not in _names(item["platforms"], name + ".platforms"):
            raise ValueError(f"{label}: unsupported module {path_to(name)}")
        edges[name] = {}
        stack.append((name, dependencies(name)))

    for root in _names(roots, f"{label} modules"):
        push(root)
        while stack:
            name, children = stack[-1]
            child = next(children, None)
            if child is None:
                stack.pop()
                done.add(name)
                ordered.append(name)
            else:
                push(child)

    types = {}
    sources = []
    seen_sources = set()
    for name in ordered:
        item = modules[name]
        location = f"{label} {name}"
        source_map = _object(item.get("sources", {}), location + ".sources")
        for source in _array(source_map.get(target, []), location + ".sources." + target):
            path = _path(source, location)
            if path not in seen_sources:
                seen_sources.add(path)
                sources.append(path)
        declarations = _array(item.get("types", []), location + ".types")
        for i, decl in enumerate(declarations):
            source = f"{location}.types[{i}]"
            guid = _guid(_object(decl, source).get("guid"), source)
            if guid in types:
                raise ValueError(f"{source}: duplicate TypeGUID {guid} from {types[guid]['module']} and {name}")
            if target not in decl:
                raise ValueError(f"{source}: missing {target} provider for {guid}")
            types[guid] = {
                "guid": guid, "module": name, "name": _identifier(decl.get("name"), source),
                "header": _path(decl.get("header"), source),
                "entry": _entry(decl[target], f"{source}.{target}"),
            }

    for i, ref in enumerate(_array(manifest.get("requires", []), "requires")):
        _object(ref, f"requires[{i}]")
        source = f"{label} {ref.get('source', '?')}/{ref.get('field', '?')}"
        guid = _guid(ref.get("guid"), source)
        type_name = _identifier(ref.get("name"), source)
        if guid not in types or types[guid]["name"] != type_name:
            # Candidate hints must not replace the failing source/field with
            # a schema error from an unselected module. Selected types were
            # already checked above.
            candidates = [name for name, item in modules.items()
                          if isinstance(item.get("types"), list)
                          and any(isinstance(t, dict) and isinstance(t.get("guid"), str)
                                  and t["guid"].lower() == guid for t in item["types"])]
            raise ValueError(f"{source}: missing provider for {type_name} {guid}, declared by {candidates}")

    return {"platform": platform, "target": target, "modules": ordered, "dependencies": edges,
            "sources": sources, "types": list(types.values())}


def render(plan):
    """Render a plan returned by resolve(), never an unchecked JSON document."""
    types = plan["types"]
    target = "Game" if plan["target"] == "game" else "Tool"
    lines = ["#include <nova/modules.hpp>"]
    lines.extend(f'#include "{header}"' for header in sorted({item["header"] for item in types}))
    lines.extend(["", "namespace nova::modules {", "", "Table SelectedTypes() noexcept {"])
    if types:
        lines.append("    static constexpr Type types[] = {")
        for item in types:
            lines.append('        {0x%(guid)sULL, "%(module)s", "%(name)s", &::%(entry)s},' % item)
        lines.extend(["    };", f"    return {{Target::{target}, types, sizeof(types) / sizeof(Type)}};"])
    else:
        lines.append(f"    return {{Target::{target}, nullptr, 0}};")
    lines.extend(["}", "", "} // namespace nova::modules", ""])
    return "\n".join(lines)


def _unique(pairs):
    obj = {}
    for name, value in pairs:
        if name in obj:
            raise ValueError(f"duplicate JSON key {name}")
        obj[name] = value
    return obj


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--project", type=Path, required=True)
    parser.add_argument("--target", choices=["tool", "game"], required=True)
    parser.add_argument("--platform", required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    try:
        project = json.loads(args.project.read_text(encoding="utf-8"), object_pairs_hook=_unique)
        roots = _object(project, "project").get("modules")
        plan = resolve(project, roots, args.target, args.platform)
        unit = render(plan)
        args.out.mkdir(exist_ok=True, parents=True)
        (args.out / "registry.cpp").write_text(unit, encoding="utf-8", newline="\n")
        (args.out / "plan.json").write_text(json.dumps(plan, indent=2) + "\n", encoding="utf-8", newline="\n")
    except (ValueError, OSError, RecursionError) as exc:
        print(f"{args.project}: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
