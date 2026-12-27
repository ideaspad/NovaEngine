"""Regression for LBMOD-01's former dependence on Python's call-stack limit."""

import importlib.util
import json
from pathlib import Path


def check_depth(resolve):
    results = []
    for size in (991, 992, 2048, 4096):
        names = [f"M{i}" for i in range(size)]
        definitions = [{"name": name, "private": names[i + 1:i + 2],
                        "sources": {"game": [f"s{i}.cpp", "shared.cpp"]}}
                       for i, name in enumerate(names)]
        project = {"definitions": definitions}
        # A second root reaches a node already visited from M0.
        roots = [names[0], names[size // 2]]
        good = resolve(project, roots, "game", "windows")
        if good["modules"] != names[::-1] or len(good["sources"]) != size + 1:
            raise RuntimeError(f"incorrect closure at depth {size}")
        for leaf, reason in (("Missing", "missing module"), (names[size // 3], "link cycle")):
            definitions[-1]["private"] = [leaf]
            expected = f"windows/game: {reason} " + " -> ".join([*names, leaf])
            try:
                resolve(project, roots, "game", "windows")
            except ValueError as exc:
                if str(exc) != expected:
                    raise RuntimeError(f"incomplete {reason} at depth {size}") from exc
            else:
                raise RuntimeError(f"accepted {reason} at depth {size}")
            definitions[-1]["private"] = []
            if resolve(project, roots, "game", "windows") != good:
                raise RuntimeError(f"recovery mismatch at depth {size}")
            results.append({"nodes": size, "rejected": reason, "diagnostic_nodes": size + 1})
    return results


if __name__ == "__main__":
    path = Path(__file__).resolve().parents[3] / "engine/bridges/registration/generate.py"
    spec = importlib.util.spec_from_file_location("registration", path)
    generator = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)
    print(json.dumps(check_depth(generator.resolve), indent=2))
