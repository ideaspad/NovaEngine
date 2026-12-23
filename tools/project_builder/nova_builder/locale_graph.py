"""Runtime2D project locale registration shared by the cooker and native emitter."""
from __future__ import annotations

import re


FIXED_LOCALES = {"localeZhHans": "zh-Hans", "localeEnUs": "en-US", "localeZhHant": "zh-Hant"}
_TAG = re.compile(r"[a-z]{2,3}(?:-[A-Z][a-z]{3})?(?:-(?:[A-Z]{2}|[0-9]{3}))?")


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
