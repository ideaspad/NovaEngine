"""Check a recorded Starport preview, then require each in-memory fault to fail."""
import argparse
from copy import deepcopy
import json
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
from cases import scenarios, verify


def challenge(directory):
    def read(name):
        return json.loads((directory / (name + ".json")).read_bytes())

    events, checks = scenarios()
    reports = {name: read(name) for name in ("shared", "split", "widen", "restore", "moved")}
    rows = read("preview")
    verify(rows, events, checks, reports)
    indices = {(row["session"], row["step"]): i for i, row in enumerate(events)}
    tests = (
        ("shared", "initial", ("candidate",), "0" * 64, "candidate"),
        ("widen", "edge-down", ("clicked",), 2, "clicked"),
        ("widen", "edge-up", ("clicked",), 0, "clicked"),
        ("widen", "edge-up", ("sprites", -4, "y"), 774, "flight position"),
        ("widen", "descent-zh-up", ("sprites", -1, "w"), 420, "button geometry"),
        ("widen", "air-en-up", ("sprites", -1, "slot"), 14, "title, language or action"),
        ("restore", "edge-down", ("entries", "1", "layer"), "placement", "field source"),
        ("boundary-1020", "boundary-up", ("clicked",), 2, "clicked"),
        ("independent", "other-edge-down", ("drawn", "state"), 0, "wrong button binding"),
        ("rebind", "stale-release", ("clicked",), 2, "clicked"),
        ("focus-loss", "stale-release", ("clicked",), 2, "clicked"),
        ("reopen", "stale-release", ("clicked",), 2, "clicked"),
        ("fail-submit", "reject", ("submitted",), True, "submission"),
        ("fail-present", "reject", ("visible", "x"), 600, "unacknowledged geometry"),
        ("moved", "edge-down", ("entries", "1", "placement"), "wrong", "placement identity"),
    )
    failures = []
    for session, step, path, value, reason in tests:
        index = indices["1080x1800/" + session, step]
        changed = rows.copy()
        target = changed[index] = deepcopy(rows[index])
        for part in path[:-1]:
            target = target[part]
        target[path[-1]] = value
        try:
            verify(changed, events, checks, reports)
        except ValueError as error:
            if not str(error).endswith(": " + reason):
                raise
            failures.append(str(error))
        else:
            raise AssertionError(f"Accepted forged {session}/{step} {path}")
    return dict(rejected=len(failures), diagnostics=failures)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recording", type=Path)
    print(json.dumps(challenge(parser.parse_args().recording), ensure_ascii=False))
