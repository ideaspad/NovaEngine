"""Replay real CPU output and mutate copies in memory, without launching Node."""
import argparse
from copy import deepcopy
import re
from pathlib import Path
from unittest.mock import patch

from check import digest, inspect, read, require, validate, write
from run_cpu import CASES, replay, verify_summary


def challenge_receipts(summary, work, pin, receipt, delivery):
    original = replay(work, receipt, delivery)
    verify_summary(summary, pin, original)
    failures = []
    for field, value in ((("runs", 0, "result", "draws", 0, 0), True),
                         (("runs", 0, "result", "draws", 0, 1), 2.0),
                         (("runs", 4, "damaged"), 1), (("node",), "0" * 64), (("nodeVersion",), "not-node")):
        damaged = deepcopy(summary)
        row = damaged
        for key in field[:-1]:
            row = row[key]
        row[field[-1]] = value
        try:
            verify_summary(damaged, pin, original)
        except RuntimeError as error:
            failures.append(dict(test=str(field), reason=str(error)))
        else:
            raise RuntimeError(f"accepted invalid summary field {field}")
    for index, command in ((1, "X:/unrelated-tool.exe"), (2, "X:/another/node.exe")):
        path = work / f"run-{index}/process.json"

        def modified(source):
            result = read(source)
            if source == path:
                result["command"][0] = command
            return result

        with patch("run_cpu.read", side_effect=modified):
            try:
                replay(work, receipt, delivery)
            except RuntimeError as error:
                failures.append(dict(run=index, test="wrong executable", reason=str(error)))
            else:
                raise RuntimeError("accepted wrong executable")
    verify_summary(summary, pin, replay(work, receipt, delivery))
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("build", "audit", "out"):
        parser.add_argument("--" + key, type=Path, required=True)
    for key in ("pin", "summary-pin"):
        parser.add_argument("--" + key, required=True)
    args = parser.parse_args()
    build, runs, out = args.build.resolve(), args.audit.resolve(), args.out.resolve()
    require(not out.is_relative_to(build) and not out.is_relative_to(runs), "external output required")
    require(digest(runs / "summary.json") == args.summary_pin, "summary drift")
    summary = read(runs / "summary.json")
    receipt, delivery = inspect(build, args.pin, False)
    rejected = challenge_receipts(summary, runs, args.pin, receipt, delivery)
    for index, (mode, label, damaged) in enumerate(CASES, 1):
        raw = runs / f"run-{index}/console.log"
        lines = raw.read_text(encoding="utf-8").splitlines()

        def reject(test, changed):
            try:
                validate(changed, mode == "managed", label == "changed", False, receipt["buildId"],
                         delivery, damaged=damaged)
            except RuntimeError as error:
                rejected.append(dict(run=index, test=test, reason=str(error)))
                return
            raise RuntimeError(f"accepted run {index} alteration {test}")

        for pos in range(len(lines)):
            reject(f"remove line {pos + 1}", lines[:pos] + lines[pos+1:])
        if damaged:
            changes = [("mount=4", "mount=5"), ("mount=", "mount=0"), ("status=11", "status=0"), ("sources=0", "sources=1")]
        else:
            for field, pattern, target in (
                ("last-ticket-overflow", r"(VALUE source=2 frame=3 serial=)\d+", "18446744073709551616"),
                ("registration-overflow", r"(registration=)\d+", "18446744073709551616"),
                ("same-generation-mount", r"(submission=2 mount=)\d+", "18446744073709551615"),
            ):
                changed, count = re.subn(pattern, lambda m: m[1] + target, "\n".join(lines), count=1)
                require(count == 1 and lines != changed.splitlines(), "missing mutation site")
                reject(field, changed.splitlines())
            changes = [("submitted=0", "submitted=1"), ("submitted=1", "submitted=0"),
                       ("retired=1", "retired=0"), ("records=1", "records=2"),
                       ("texel=ff0000ff", "texel=00ff00ff"), ("bits=3f800000", "bits=3f000000"),
                       ("submission=2", "submission=1"), ("released=1", "released=0"),
                       ("source=2", "source=1"), ("alpha=255", "alpha=254"),
                       (delivery["contentRevision"], "0" * 64), (delivery["buildId"], "1" * 64)]
        for before, after in changes:
            changed = "\n".join(lines).replace(before, after, 1).splitlines()
            require(lines != changed, "missing target " + before)
            reject(before, changed)
        reject("duplicate end", lines + lines[-1:])
        reject("reordered", [lines[1], lines[0], *lines[2:]])
    verify_summary(summary, args.pin, replay(runs, receipt, delivery))
    out.mkdir(parents=True)
    write(out / "negative.json", dict(pin=args.pin, summary=args.summary_pin, rejected=len(rejected), cases=rejected))
    print(len(rejected), "rejected", digest(out / "negative.json"))


if __name__ == "__main__":
    main()
