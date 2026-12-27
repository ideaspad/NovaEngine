"""Negative checks against a completed Chrome receipt. No launches, network or writes."""
import argparse
from copy import deepcopy
import json
from pathlib import Path

from run_chrome import audit, check_process, inspect, read, require, validate_page


def reject(test, function, *args):
    try:
        function(*args)
    except RuntimeError as error:
        return {"test": test, "reason": str(error)}
    raise RuntimeError("accepted changed evidence: " + test)


def review(app, pin, folder, summary_pin):
    deployment = inspect(app, pin)
    summary = audit(deployment, folder, summary_pin)
    failures = [reject("publication pin", inspect, app, "invalid"),
                reject("summary pin", audit, deployment, folder, "invalid"),
                reject("wrong native", audit, dict(deployment, native="unknown"), folder, summary_pin)]
    for index, run in enumerate(summary["runs"], 1):
        current = folder / f"run-{index}"
        plan = read(current / "plan.json")
        plan["site"] = deployment["site"]
        original = read(current / "observed.json")
        process = read(current / "process.json")
        launch = (current / "driver.log").read_text(encoding="utf-8")
        prefix = f"run {index} "

        def page(test, changed):
            failures.append(reject(prefix + test, validate_page, plan, changed))

        page("pooled run", dict(original, run=summary["runs"][-index]["run"]))
        page("unexpected page error", dict(original, errors=["unhandled error"]))
        page("missing shutdown", dict(original, lifecycle=original["lifecycle"][:-1]))
        page("stalled tail", dict(original, tail=dict(original["tail"], frames=[1, 1])))
        page("wrong terminal URL", dict(original, tail=dict(original["tail"], href="about:blank")))
        for channel in ("traffic", "responses"):
            rows = original[channel]
            first = next(row for row in rows if row["status"] == 200)
            other = [row for row in rows if row is not first]
            page(channel + " missing file", dict(original, **{channel: other}))
            page(channel + " duplicate file", dict(original, **{channel: rows + [first]}))
            page(channel + " hash drift", dict(original, **{channel: other + [dict(first, sha256="unknown")]}))
            page(channel + " length drift", dict(original, **{channel: other + [dict(first, bytes=1)]}))
        console = original["console"]
        for number in range(len(console)):
            page(f"drop line {number + 1}", dict(original, console=console[:number] + console[number+1:]))
        for target, replacement in (("rejected=202", "rejected=201"), ("generation=7", "generation=6"),
                                    ("registration=3", "registration=2"), ("cancelled=1", "cancelled=0"),
                                    ("context=vector-22", "context=injected"), ("mode=2 code=12", "mode=2 code=0"),
                                    ("closed=1", "closed=0")):
            changed = deepcopy(original)
            event = next(row for row in changed["console"] if target in row["text"])
            event["text"] = event["text"].replace(target, replacement)
            page(target, changed)
        for line in run["result"]["diagnosticLines"]:
            changed = deepcopy(original)
            event = next(row for row in changed["console"] if row["text"].endswith(f" line={line}"))
            event["text"] += "1"
            page(f"wrong source line {line}", changed)
        for number in (0, -1):
            changed = deepcopy(original)
            changed["console"][number]["source"] = "about:blank"
            page(f"unexpected source {number}", changed)
        page("duplicated OK", dict(original, console=console + console[-1:]))
        page("extra warning", dict(original, console=console + [dict(console[-1], type="warning")]))
        failures.append(reject(prefix + "driver exit", check_process, plan, dict(process, exit=1), launch))
        failures.append(reject(prefix + "Chrome exit", check_process, plan, process,
                               launch.replace("exitCode=0", "exitCode=7")))
        failures.append(reject(prefix + "profile cleanup", check_process, plan, process,
                               launch.replace("finished temporary directories cleanup", "interrupted")))
    require(audit(deployment, folder, summary_pin) == summary, "original no longer passes")
    return dict(receipt=pin, summary=summary_pin, rejected=len(failures), cases=failures)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--audit", type=Path, required=True)
    parser.add_argument("--summary-pin", required=True)
    args = parser.parse_args()
    print(json.dumps(review(args.app.resolve(), args.pin, args.audit.resolve(), args.summary_pin), indent=2))


if __name__ == "__main__":
    main()
