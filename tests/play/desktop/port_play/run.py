"""PLROUND-02 Starport preview. Record A, stage B mid-flight, then cold-start twice and after a kill."""
from __future__ import annotations

import argparse
import json
from pathlib import Path
import sys
from time import perf_counter_ns

HERE = Path(__file__).resolve().parent
DRIVER = HERE.parents[1] / "flow/driver"
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(DRIVER))
try:
    import port_check as port
    import update
finally:
    del sys.path[:2]

require, pin = port.require, port.check.pin
SESSIONS = (
    ("control", "A", "language"),
    ("stage", "A", "normal"),
    ("candidate", "B", "normal"),
    ("offline", "B", "reverse-stop"),
    ("restart", "B", "restart"),
)


def _save(path, value):
    with path.open("x", encoding="utf-8", newline="\n") as out:
        json.dump(value, out, sort_keys=True, ensure_ascii=False, allow_nan=False, indent=2)
        out.write("\n")


def _scope(inputs):
    update.verify_inputs(inputs)
    require(inputs["profile"] == "preview" and inputs["application"] == "starport", "wrong game or profile")


def _window(force):
    sys.path.insert(0, str(DRIVER))
    try:
        import window
    finally:
        sys.path.pop(0)
    if not force:
        return window.Window

    class StopAfterPress(window.Window):
        # The timed interruption concerns only this driver's child. Preserve
        # its process identity, the pending input and the original replies.
        def _shutdown(self):
            if (self._child is None or self._child.poll() is not None or not self.trace["frames"]
                    or "error" in self.trace or self.trace["frames"][-1]["name"] != "pending-language"):
                return super()._shutdown()
            try:
                self.trace["probeEnd"] = window.probe.observe(self._child, self.exe, profile="preview")
                self.trace.update(killNs=perf_counter_ns(), forcedStop=True)
                self._child.kill()
                self.returncode = self._child.wait(timeout=12)
            finally:
                if self._child.poll() is None:
                    self._child.kill()
                    self._child.wait(timeout=8)
                self._child.stdin.close()
                self._child.stdout.close()
            require(self.returncode != 0, "expected interrupted process")
    return StopAfterPress


def _session(out, key, version, case, live):
    inputs = live.inputs
    directory = out / key
    selected = update.expected(inputs, version)
    live.check()
    window = _window(case == "reverse-stop")
    with window(live.app, directory, port.CANVAS, port.DIVISOR, local=out / "users",
                expected_business=selected) as client:
        save = Path(client.start["saveRoot"])

        def publish():
            update.publish(inputs, save, directory, live)

        if version == "B":
            update.snapshot(inputs, save, directory, "before", live)
        client.frame("initial", sample=True)
        if version == "B":
            update.snapshot(inputs, save, directory, "after", live)
        port.drive(client, version, started=True, case=case, publish=publish if key == "stage" else None)
    live.check()


def _sequence(results, ready):
    rows = [results[name] for name, *_ in SESSIONS]
    require(len({r["session"] for r in rows}) == len(rows) and len({r["saveRoot"] for r in rows}) == 1
            and len({r["revision"] for r in rows}) == 1
            and all(a["endNs"] < b["launchNs"] for a, b in zip(rows, rows[1:])), "not cold launches on one save")
    requests = [identifier for row in rows for identifier in row["requests"]]
    require(len(set(requests)) == len(requests), "action leaked across instances")
    staged = results["stage"]["milestones"]
    require(staged["rise-5"]["observed"] < ready["beginNs"] < ready["endNs"] < staged["air-en"]["observed"],
            "stage not during A flight")
    require(staged["relaunch"]["launched"] and staged["relaunch"]["landings"] == 1,
            "staging changed the running A")
    for session in ("candidate", "restart"):
        m = results[session]["milestones"]
        require(m["denied"]["pixels"] == m["resume"]["pixels"] == m["old-button-up"]["pixels"]
                and m["still-locked"]["picture"]["prompt"] == "切换", "suspension changed the lock")
        require(m["switch-at-400"]["aboveFloor"] > 1.6 and not m["switch-at-400"]["grounded"]
                and m["first-ground"]["grounded"] and m["no-auto-launch"]["grounded"]
                and m["relaunch"]["launched"] and m["unrestricted"]["landings"] == 2,
                "missing ground release or second flight")
    require(results["offline"]["milestones"]["denied"]["picture"]["prompt"] == "SWITCH",
            "expected the English switch prompt after mid-air reversal")


def replay(out, inputs):
    _scope(inputs)
    ready = update.publish(inputs, None, out / "stage")
    result = {}
    for key, version, case in SESSIONS:
        directory = out / key
        row = port.audit(directory, update.expected(inputs, version), case=case)
        require(all(row[k] == inputs[k] for k in ("exePin", "hostPin", "baselinePin")),
                "different installed client")
        first = key == "candidate"
        health = update.health(inputs, directory, version, first=first)
        if version == "B":
            before = update.snapshot(inputs, None, directory, "before")
            after = update.snapshot(inputs, None, directory, "after")
            update.verify_chain(inputs, ready, before, after, first)
            require(before["generation"] == health["generation"]
                    and before["journal"]["Attempt"] == health["attempt"], "different activation")
            row.update(before=before["pin"], after=after["pin"])
        result[key] = row
    _sequence(result, ready)
    totals = {key: sum(r[key] for r in result.values()) for key in ("frames", "samples", "actions")}
    return dict(ok=True, schema="nova.play.starport.update.preview.v1", task="PLROUND-02",
                inputs=inputs, ready=ready, windows=len(result), runs=result, **totals)


def collect(out, live):
    _scope(live.inputs)
    require(not out.exists() and not any(out.is_relative_to(path) for path in
            (port.cards.ROOT, live.app, live.candidate)), "use a fresh external output outside app and candidate")
    out.mkdir(parents=True)
    _save(out / "inputs.json", live.inputs)
    phase = "begin"
    try:
        for phase, version, case in SESSIONS:
            _session(out, phase, version, case, live)
        phase = "review"
        report = replay(out, live.inputs)
        _save(out / "report.json", report)
        return report
    except Exception as error:
        _save(out / "failure.json", dict(ok=False, phase=phase, reason=str(error)))
        raise


def verify(out, digest):
    require(pin(out / "report.json") == digest, "report digest mismatch")
    original = json.loads((out / "report.json").read_bytes())
    require(json.loads((out / "inputs.json").read_bytes()) == original["inputs"], "changed inputs")
    report = replay(out, original["inputs"])
    require(report == original, "offline replay differs")
    return report


def main():
    cli = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    mode = cli.add_mutually_exclusive_group(required=True)
    mode.add_argument("--app", type=Path)
    mode.add_argument("--verify", type=Path)
    for name in ("candidate", "dotnet", "issuer", "out"):
        cli.add_argument("--" + name, type=Path)
    for name in ("trust", "sdk-pin", "pin"):
        cli.add_argument("--" + name)
    args = cli.parse_args()
    live_args = (args.candidate, args.dotnet, args.issuer, args.trust, args.sdk_pin)
    if args.app:
        if not (args.out and all(live_args)) or args.pin:
            cli.error("capture requires --candidate --dotnet --issuer --trust --sdk-pin --out")
        directory = args.out.resolve()
        report = collect(directory, update.Live(args.app, *live_args))
    else:
        if not args.pin or args.out or any(live_args):
            cli.error("supply only --verify and --pin")
        directory = args.verify.resolve(strict=True)
        report = verify(directory, args.pin)
    print(json.dumps({k: report[k] for k in ("ok", "windows", "frames", "samples", "actions")} |
                     {"pin": pin(directory / "report.json")}))


if __name__ == "__main__":
    main()
