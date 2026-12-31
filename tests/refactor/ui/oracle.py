"""RFUI-01. Check the installed C++ consumer's CPU observations independently.

The caller supplies presentation receipts and fixed Chinese text metrics. No
display, physical pointer, system fonts or business service is used here.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess


NONE = 2**32 - 1
PASS, BLOCK, RECEIVE = 0, 1, 2
OK, INVALID, TREE, ACTION, MISSING, MEASURE, CAPACITY, STALE, NOT_PRESENTED, UNAVAILABLE = range(10)


def hit(label, x, y, policy=PASS, row=NONE, action=0):
    return ["hit", label, x, y, policy, row, action]


def state(label, status, shown=1, focus=2, candidate=0, binding=1):
    return ["state", label, status, candidate, shown, 200 + shown, binding, focus]


def box(label, x, y, width, height, scale=1):
    return ["box", label, scale, 0, x, 0, scale, y, 0, 0, width, height]


def expected():
    # The right button starts at (660, 238). +100 must flip only on a
    # successful presentation. Both old and new right edges are exclusive.
    yield hit("empty", 720, 270)
    yield state("focus", OK)
    yield box("left", 180, 238, 120, 64)
    yield box("narrow", 660, 238, 80, 64)
    yield hit("narrow inside", 739.5, 270, RECEIVE, 2, 1017)
    yield hit("narrow edge", 740, 270)
    yield hit("narrow 100", 760, 270)
    yield state("candidate", OK, candidate=2)
    yield box("pending", 660, 238, 120, 64)
    yield hit("pending", 760, 270)
    yield state("foreign target", STALE, candidate=2)
    yield state("wrong frame", STALE, candidate=2)
    yield state("not presented", NOT_PRESENTED)
    yield hit("failed 100", 760, 270)
    yield hit("failed inside", 720, 270, RECEIVE, 2, 1017)
    yield state("late success", STALE)
    yield state("reuse version", STALE)
    yield state("reuse submission", STALE, candidate=3)
    yield state("retry", OK, shown=3)
    yield box("wide", 660, 238, 120, 64)
    yield ["source", 0xFE00000000000010, 17, 1, 9, 11, 17, 4]
    yield hit("wide origin", 660, 238, RECEIVE, 2, 1017)
    yield hit("wide 100", 760, 270, RECEIVE, 2, 1017)
    yield hit("wide 120", 780, 270)
    yield hit("wide bottom", 720, 302)
    yield hit("sibling", 240, 270, RECEIVE, 1, 1016)

    yield state("bad signature", ACTION)
    yield hit("prior action", 720, 270, RECEIVE, 2, 1017)
    yield state("focus follows source", OK, shown=2, focus=1)
    yield hit("reordered", 720, 270, RECEIVE, 1, 1017)
    yield state("new action", OK, shown=3, focus=NONE)
    yield hit("new action", 720, 270, RECEIVE, 1, 2017)
    yield state("revoked candidate", STALE, shown=3, focus=NONE)
    yield hit("revoked", 720, 270, BLOCK, 1)
    yield state("old binding", STALE, shown=3, focus=NONE)
    yield state("binding restored", OK, shown=5, focus=NONE, binding=2)
    yield hit("restored", 720, 270, RECEIVE, 1, 2017)

    yield hit("pass", 720, 270, RECEIVE, 2, 1017)
    yield hit("block", 720, 270, BLOCK, 3)
    yield hit("front", 720, 270, RECEIVE, 3, 303)
    yield hit("disabled front", 720, 270, BLOCK, 3)
    yield state("disabled focus", UNAVAILABLE, shown=4, focus=NONE)
    yield hit("disabled parent", 720, 270, BLOCK, 2)

    # Target 320x200, insets 16/12/24/20, scale 2. Child panel begins at
    # (76, 52), ends at (276, 252), and is clipped by the safe bottom (180).
    yield hit("unscaled", 60, 40, RECEIVE, 2, 1017)
    yield box("scaled", 116, 72, 120, 64, scale=2)
    yield ["clip", 76, 52, 200, 128]
    yield hit("old point", 60, 40)
    yield hit("scaled origin", 116, 72, RECEIVE, 2, 1017)
    yield hit("inside clip", 275.5, 179.5, RECEIVE, 2, 1017)
    yield hit("nested clip", 276, 100)
    yield hit("safe bottom", 140, 180)
    yield hit("safe inside", 219.5, 100, RECEIVE, 2, 1017)
    yield hit("safe right", 220, 100)

    # Column padding 3, gap 4. The label is two em and the button is
    # constrained to 36x14. Theme changes reach the button too, but its
    # color must not inherit the adjacent label's zero-valued override.
    yield box("small column", 0, 0, 42, 36)
    yield box("small button", 3, 19, 36, 14)
    yield ["theme before", 0xFFFFFFFF]
    yield hit("small", 12, 20, RECEIVE, 2, 1017)
    yield state("measure failed", MEASURE)
    yield hit("preserved", 12, 20, RECEIVE, 2, 1017)
    yield state("larger font", OK, shown=2)
    yield box("large column", 0, 0, 54, 48)
    yield box("large text", 3, 3, 48, 24)
    yield box("large button", 3, 31, 36, 14)
    yield ["theme after", 0x112233FF]
    # Family, size, weight from the theme, motion local, zero color from the instance.
    yield ["text", 1, 2 | 4 | 8, 64, 1, 0, 24, 125, 48, 24, 18, 1, 1]
    yield hit("before reflow", 12, 20)
    yield hit("after reflow", 12, 32, RECEIVE, 2, 1017)
    yield box("scaled column", 0, 0, 54, 48, scale=1.5)
    yield box("scaled button", 4.5, 46.5, 36, 14, scale=1.5)
    yield ["scaled metrics", 72, 36]
    yield hit("fractional", 58, 48, RECEIVE, 2, 1017)
    yield hit("fractional edge", 58.5, 48)

    for label, status in (("scale", INVALID), ("insets", INVALID), ("self parent", TREE), ("duplicate", TREE),
                          ("missing effect", MISSING), ("min max", INVALID), ("missing action", ACTION),
                          ("path overflow", CAPACITY)):
        yield state(label, status)
    yield ["full path", 256, 256]
    yield box("row", 128, 238, 80, 64)
    yield hit("row gap", 124, 270)
    yield hit("row start", 128, 270, RECEIVE, 2, 1017)
    yield state("clear focus", OK, shown=2, focus=NONE)


def verify(raw: bytes) -> int:
    lines = raw.decode("utf-8").splitlines()
    wanted = list(expected())
    if len(lines) != len(wanted):
        raise ValueError(f"Expected {len(wanted)} records, got {len(lines)}")
    for number, (line, reference) in enumerate(zip(lines, wanted), 1):
        actual = json.loads(line)
        # Samples use exact integral and binary-fraction coordinates. Also
        # distinguish boolean indicators from numeric IDs and counters.
        if json.dumps(actual, allow_nan=False) != json.dumps(reference, allow_nan=False):
            raise ValueError(f"Record {number}: expected {reference!r}, got {actual!r}")
    return len(lines)


def run(exe: Path, out: Path) -> dict:
    exe = Path(exe).resolve(strict=True)
    out = Path(out).resolve()
    # The oracle can also be staged alongside the external consumer.
    if any((parent / "scripts/agent_claims.py").is_file() for p in (out, exe) for parent in p.parents):
        raise ValueError("Use an external installed consumer and a fresh external output directory")
    out.mkdir(parents=True)
    binary = hashlib.sha256(exe.read_bytes()).hexdigest()
    events = out / "events.jsonl"
    with events.open("wb") as stdout, (out / "stderr.log").open("wb") as stderr:
        subprocess.run([exe], cwd=out, stdout=stdout, stderr=stderr, timeout=30, check=True)
    if hashlib.sha256(exe.read_bytes()).hexdigest() != binary:
        raise ValueError("Consumer changed during execution")
    raw = events.read_bytes()
    summary = {
        "task": "RFUI-01-CASES",
        "scope": "installed C++ layout, CPU receipts, fixed text metrics",
        "executable": str(exe),
        "binarySha256": binary,
        "eventsSha256": hashlib.sha256(raw).hexdigest(),
        "records": verify(raw),
    }
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return summary


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    options = parser.parse_args()
    print(json.dumps(run(options.exe, options.out)))
