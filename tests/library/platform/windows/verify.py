"""Run one pinned Windows SDK package twice, or check its evidence offline."""

import argparse
import json
import os
import platform
import subprocess
import sys
from datetime import datetime, timezone
from pathlib import Path, PureWindowsPath
from time import monotonic, perf_counter_ns, sleep

from desktop import Desktop
from evidence import (PPM, RUNS, STEPS, digest, expected_color, load, num, parse,
                      ready, require, review, unpack)


def save(path, data):
    with path.open("x", encoding="utf-8") as output:
        json.dump(data, output, ensure_ascii=False, sort_keys=True, indent=2)
        output.write("\n")


def observe(api, child, hwnd, directory, step, i, action, size, version, log, identity):
    # Allow for process creation and a cold driver on a contended build host.
    # These deadlines are hang detection, never performance thresholds.
    deadline = monotonic() + (90 if action == "boot" else 45)
    rows = []
    while monotonic() < deadline:
        if action == "close":
            child.wait(timeout=45)
        while True:
            offset = log.tell()
            line = log.readline()
            if not line:
                break
            if not line.endswith(b"\n"):
                require(action != "close", "incomplete last line")
                log.seek(offset)
                break
            rows.append(parse(line.decode("ascii").strip()))
        if action == "close":
            require(child.returncode == 0, f"exit code {child.returncode}")
            return hwnd, len(rows)
        require(child.poll() is None, f"process exited during {action}: {child.returncode}")
        if hwnd is None:
            hwnd = api.lookup(child.pid)
            if hwnd is not None and not api.focused(hwnd, child.pid):
                api.activate(hwnd)
        match = ready(rows, action, size, version)
        if match and hwnd:
            if action == "minimize":
                if (api.iconic(hwnd) and api.foreground() != hwnd
                        and perf_counter_ns() - step["beginNs"] >= 250_000_000):
                    step["iconic"] = True
                    return hwnd, len(rows)
            elif version is None:
                return hwnd, len(rows)
            else:
                expected = expected_color(identity, version)
                require(tuple(num(match, k) for k in "rgba") == expected + (255,),
                        f"unexpected D3D12 color at {action} {match}")
                capture = api.capture(hwnd, child.pid, size)
                if capture:
                    patch, center, dpi = capture
                    if all(abs(a - b) <= 3 for a, b in zip(patch[12:15], expected)):
                        step.update(observedNs=perf_counter_ns(), screen=center, dpi=dpi,
                                    frame=num(match, "frame"), present=num(match, "present"))
                        path = directory / f"{i:02}.ppm"
                        path.write_bytes(PPM + patch)
                        step["sha256"] = digest(path)
                        if action in ("boot", "restore"):
                            step["query"] = api.query(hwnd, child.pid)
                        step["metric"] = api.measure(child.pid, modules=action == "boot")
                        return hwnd, len(rows)
                    step["lastMismatch"] = list(patch[12:15])
        sleep(0.01)
    if hwnd and api.owned(hwnd, child.pid):
        step["timeoutState"] = {"foreground": api.foreground() == hwnd,
                                "visible": bool(api.visible(hwnd)), "iconic": bool(api.iconic(hwnd)),
                                "size": api.size(hwnd)}
    raise TimeoutError(f"{i} {action}, hwnd={hwnd}, {len(rows)} events, "
                       f"last={rows[-2:]}, mismatch={step.get('lastMismatch')}")


def exercise(api, directory, package, identity):
    directory.mkdir()
    work = directory / "cwd"
    work.mkdir()
    exe = package / "app" / "NovaGame.exe"
    trace = {"package": identity, "steps": [], "utc": datetime.now(timezone.utc).isoformat()}
    stdout, stderr = directory / "stdout.log", directory / "stderr.log"
    hwnd = None
    lines = 0
    with stdout.open("xb") as out, stderr.open("xb") as err, stdout.open("rb") as log:
        trace["launchNs"] = perf_counter_ns()
        child = subprocess.Popen([str(exe)], cwd=work, stdin=subprocess.DEVNULL,
                                 stdout=out, stderr=err, creationflags=subprocess.CREATE_NO_WINDOW)
        trace["pid"] = child.pid
        try:
            for i, (action, size, version) in enumerate(STEPS):
                step = {"action": action, "beginNs": perf_counter_ns()}
                trace["steps"].append(step)
                if action != "boot":
                    api.action(hwnd, child.pid, action, size)
                hwnd, count = observe(api, child, hwnd, directory, step, i, action,
                                      size, version, log, identity)
                if action == "uncapture" and size == STEPS[0][1]:
                    # Collect steady frames separately from input-triggered readbacks.
                    before = perf_counter_ns()
                    sleep(1)
                    require(api.focused(hwnd, child.pid), "foreground changed while sampling")
                    step["idleNs"] = perf_counter_ns() - before
                lines += count
                step.update(endLine=lines, endNs=perf_counter_ns())
                trace["hwnd"] = hwnd
        except BaseException as error:
            trace["error"] = str(error)
            raise
        finally:
            if child.poll() is None:
                # No process-name lookup, no broadcast. Keep partial evidence on failure.
                if not hwnd:
                    hwnd = api.lookup(child.pid)
                    trace["hwnd"] = hwnd
                if api.owned(hwnd, child.pid):
                    api.post(hwnd, 0x0010, 0, 0)
                try:
                    child.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    trace["forcedStop"] = True
                    child.kill()
                    child.wait(timeout=5)
            trace.update(returncode=child.returncode)
            trace["stdout.log"] = digest(stdout)
            trace["stderr.log"] = digest(stderr)
            save(directory / "trace.json", trace)


def check_relocation(root, captured, report_pin, pin, variant_half):
    require(captured.is_absolute() and ".." not in captured.parts, "expected an absolute captured package")
    require(digest(root / "report.json") == report_pin, "report pin")
    require(load(root / "report.json")["environment"] == digest(root / "environment.json"),
            "changed recorded environment")
    argv = load(root / "environment.json")["argv"]
    require(isinstance(argv, list) and all(isinstance(a, str) for a in argv), "bad capture arguments")
    for flag in ("--package", "--pin", "--out"):
        require(argv.count(flag) == 1 and argv.index(flag) + 1 < len(argv), "missing capture option " + flag)
    require(PureWindowsPath(argv[argv.index("--package") + 1]) == captured
            and argv[argv.index("--pin") + 1] == pin and argv.count("--variant-half") == int(variant_half)
            and "--replay" not in argv, "capture command mismatch")


def run(args):
    package = args.package.resolve(strict=True)
    root = (args.out or args.replay).resolve()
    repo = next(p for p in Path(__file__).resolve().parents
                if (p / "AGENTS.md").is_file() and (p / "scripts/agent_claims.py").is_file())
    require(not package.is_relative_to(repo) and not root.is_relative_to(repo),
            "package and evidence must be outside the source tree")
    require(not root.is_relative_to(package) and not package.is_relative_to(root),
            "package and evidence must be disjoint")
    if args.captured_package is not None or args.report_pin is not None:
        require(args.replay and args.captured_package and args.report_pin,
                "relocation requires --replay, --captured-package and --report-pin together")
        check_relocation(root, args.captured_package, args.report_pin, args.pin, args.variant_half)
    identity = unpack(package, args.pin, args.variant_half)
    require(len(identity["revisions"]) == 2, "desktop switching exercise requires two revisions")
    if args.out:
        require(os.name == "nt", "live run requires Windows x64")
        root.mkdir(parents=True)
        api = Desktop()
        save(root / "environment.json", {
            "os": platform.platform(), "machine": platform.machine(), "cpu": platform.processor(),
            "desktop": api.display(),
            "host": platform.node(), "python": platform.python_version(),
            "argv": sys.argv, "cache": "fresh process, immediate restart, OS caches retained",
            "input": "targeted Win32 messages", "screen": "DWM flush + GDI center 3x3",
            "load": "single character, scripted interactions, no frame rate target",
            "timing": "Windows performance counter, ns from perf_counter_ns",
            "unavailable": ["no GPU timestamp in the SDK receipt", "display scanout timestamps",
                            "thermal", "power",
                            "driver cache state", "network bytes (local deployment)"],
        })
    reports = {}
    for name in RUNS:
        if args.out:
            exercise(api, root / name, package, identity)
            require(identity == unpack(package, args.pin, args.variant_half),
                    "changed deployment after " + name)
        reports[name] = review(root / name, package, identity, captured_package=args.captured_package)
    report = {"package": identity, "runs": reports,
              "environment": digest(root / "environment.json")}
    require(reports["first"]["trace"] != reports["restart"]["trace"],
            "reused startup trace")
    require(all(reports["first"][k] == reports["restart"][k] for k in ("vendor", "device")),
            "different GPUs across startup runs")
    if args.out:
        save(root / "report.json", report)
    else:
        require(load(root / "report.json") == report, "report disagrees with replay")
    print(json.dumps({"report": str(root / "report.json"),
                      "sha256": digest(root / "report.json"), "package": identity}))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--package", required=True, type=Path, help="directory with app/ and receipt.json")
    parser.add_argument("--pin", required=True, help="expected lowercase receipt.json SHA-256")
    parser.add_argument("--captured-package", type=PureWindowsPath,
                        help="absolute package directory at capture time for relocated offline replay")
    parser.add_argument("--report-pin", help="independently frozen report.json SHA-256 for relocated replay")
    parser.add_argument("--variant-half", action="store_true",
                        help="separate managed development diagnostic with 50%% opacity")
    target = parser.add_mutually_exclusive_group(required=True)
    target.add_argument("--out", type=Path, help="new live evidence directory, exclusive desktop required")
    target.add_argument("--replay", type=Path, help="existing evidence directory, no process started")
    run(parser.parse_args())


if __name__ == "__main__":
    main()
