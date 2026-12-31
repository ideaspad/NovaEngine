"""RFUI-03. Independent checks for the fixed CPU workload and raw records."""
import argparse
from hashlib import sha256
import json
from pathlib import Path


PROBES = (-1, 0, 79, 80, 100, 119, 120)
SIDES = ("legacy", "candidate")


def require(ok, message):
    if not ok:
        raise ValueError(message)


def number(value, label, minimum=0):
    require(type(value) is int and minimum <= value < 2**64, f"invalid {label}: {value!r}")
    return value


def same(actual, expected, label):
    # JSON booleans must never count as process IDs, frame counters or QPC ticks.
    if json.dumps(actual, sort_keys=True, allow_nan=False) != json.dumps(expected, sort_keys=True, allow_nan=False):
        raise ValueError(f"{label}: expected {expected!r}, got {actual!r}")


def unique(pairs):
    fields = dict(pairs)
    require(len(fields) == len(pairs), "duplicate JSON field")
    return fields


def reject(value):
    raise ValueError(f"non-finite JSON number: {value}")


def decode(line):
    return json.loads(line, object_pairs_hook=unique, parse_constant=reject)


def records(path, checksum):
    # Hash the exact bytes examined in this pass, including line endings.
    with path.open("rb") as stream:
        for line_no, line in enumerate(stream, 1):
            checksum.update(line)
            try:
                row = decode(line)
            except ValueError as exc:
                raise ValueError(f"{path.name}:{line_no}: {exc}") from exc
            yield line_no, row


def save(out, operation, *args):
    out = out.resolve()
    require(not out.is_relative_to(Path(__file__).resolve().parents[4]), "use a fresh external output directory")
    out.mkdir(parents=True)
    try:
        summary = operation(*args)
    except (ValueError, OSError) as exc:
        (out / "failure.json").write_text(json.dumps({"firstDifference": str(exc)}) + "\n", encoding="utf-8")
        raise
    (out / "summary.json").write_text(json.dumps(summary, indent=2, allow_nan=False) + "\n", encoding="utf-8")
    return summary


CASES = ("normal", "failed", "wide", "narrow", "blocked", "disabled", "scaled", "restored",
         "capture", "rebind", "reused", "reset")

# Frozen observations of the locked adapter. Only these exact releases
# differ from the intended half-open hit and capture rules.
LEGACY_RELEASES = {4: 1017, 11: 1017, 21: 1017, 25: 1017, 45: 1017, 49: 1017, 54: 1018, 58: 1018, 65: 1017}


def plan(backend):
    """Coordinates and action expectations are independent of observed geometry."""
    for case in CASES:
        width = 120 if case in ("failed", "wide", "scaled") else 80
        scale = 1.5 if case == "scaled" else 1
        key = 18 if case in ("rebind", "reused") else 17
        source = f"comparison.rml#claim{key}" if backend == "legacy" else f"{key}/4/9/11"
        visible = 80 if case == "failed" else width
        left, top, span, height = (int(x * scale) for x in (660, 238, visible, 64))
        offsets = (119, 150, 180) if case == "scaled" else (40,) if case in ("capture", "rebind") else PROBES
        for offset in offsets:
            hit = 0 <= offset < span and case not in ("blocked", "disabled", "rebind")
            yield {"backend": backend, "case": case, "width": width, "scale": scale,
                   "blocked": case == "blocked", "enabled": case != "disabled", "key": key,
                   "present": case != "failed", "rect": [left, top, span, height], "source": source,
                   "x": left + offset, "y": top + height // 2,
                   "down": None if case == "rebind" else 0,
                   "up": None if case == "capture" else 1000 + key if hit else 0}


def verify(path, backend):
    path = Path(path)
    checksum = sha256()
    rows = records(path, checksum)
    previous = 0
    cases = {}
    differences = []
    total = 0
    for total, expected in enumerate(plan(backend), 1):
        _, row = next(rows, (None, None))
        case = expected["case"]
        where = f"{path.name}:{total} {case}"
        require(type(row) is dict, f"{where}: missing or invalid record")
        require(row.keys() == expected.keys() | {"version"}, f"{where}: wrong fields")
        version = number(row["version"], f"{where}.version", 1)
        require(version >= previous, f"{where}: layout version decreased")
        if case in cases or case == "failed":
            same(version, previous, f"{where}.version")
        if case in ("wide", "narrow") and case not in cases:
            require(version > previous, f"{where}: stale width version")
        if backend == "legacy" and total in LEGACY_RELEASES:
            observed = LEGACY_RELEASES[total]
            same(row["up"], observed, f"{where}.historical release")
            differences.append({"line": total, "case": case, "x": expected["x"], "y": expected["y"],
                                "expected": expected["up"], "observed": observed,
                                "reason": "capture transferred on rebind" if case == "rebind" else "inclusive right edge"})
            expected["up"] = observed
        for key, wanted in expected.items():
            actual = row[key]
            if key == "scale":
                require(type(actual) in (int, float) and actual == wanted, f"{where}: unexpected scale {actual!r}")
            else:
                same(actual, wanted, f"{where}.{key}")
        previous = version
        data = cases.setdefault(case, {"rect": row["rect"], "version": version, "source": row["source"],
                                       "probes": 0, "actions": []})
        data["probes"] += 1
        if row["up"]:
            data["actions"].append([row["x"], row["y"], row["up"]])
    require(next(rows, None) is None, f"{path.name}:{total + 1}: extra record")
    return {"records": total, "sha256": checksum.hexdigest(), "cases": cases,
            "semanticPass": not differences, "differences": differences}


def compare(legacy, candidate):
    checked = {side: verify(path, side) for side, path in zip(SIDES, (legacy, candidate))}
    gaps = checked["legacy"]["differences"]
    return {"task": "RFUI-03-ORACLE", "passed": True, "semanticPass": not gaps,
            "firstDifference": gaps[0] if gaps else None,
            "workloadComparable": False, "backends": checked,
            "scope": "CPU layout and actions. DOM event delivery and native control dispatch have different work."}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for flag in ("legacy", "candidate", "out"):
        parser.add_argument("--" + flag, type=Path, required=True)
    args = parser.parse_args()
    save(args.out, compare, args.legacy, args.candidate)
