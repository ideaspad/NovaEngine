"""Offline verification of the RFPORT-04-REDMI System WebView run and cleanup."""
from __future__ import annotations

import argparse
import copy
from hashlib import sha256
import importlib.util
import json
import math
from pathlib import Path
import re
import sys
from uuid import UUID


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
DESKTOP_PIN = "a9bc12d38c105f4ff194f8565462b46b1c14acc6b8aaec882dea8f633be319f3"
SITE_PIN = "63bbda474e19fb2228548aa9318af2b87ad3a6edfbcefc7b6582d9eaf686e326"
HOST, PHONE = 48627, 48628
AUTHORITY = f"127.0.0.1:{PHONE}"
ORIGIN = "http://" + AUTHORITY
DEVICE = {"model": "22041216C", "device": "xaga", "abi": "arm64-v8a", "android": "14"}
ORDER = ("first", "mixed", "retry", "disconnect", "offline", "lost", "late", "recovered", "complete")
SCRIPTS = ("mobile.py", "verify_mobile.py", "shell_apk.py", "verify.py", "build.py")


def sibling(name):
    spec = importlib.util.spec_from_file_location("rfport04_" + name, HERE / (name + ".py"))
    module = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = module
    spec.loader.exec_module(module)
    return module


def load_desktop():
    # Keep other targets' build modules intact when reviewing several runs.
    previous = sys.modules.get("build")
    sys.modules["build"] = sibling("build")
    try:
        return sibling("verify")
    finally:
        if previous is None:
            del sys.modules["build"]
        else:
            sys.modules["build"] = previous


def require(condition, message):
    if not condition:
        raise ValueError(message)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def sources():
    files = [HERE / name for name in SCRIPTS] + [ROOT / "tests/refactor/startup/run.py"]
    return {f.relative_to(ROOT).as_posix(): digest(f) for f in files}


def document(data):
    def unique(pairs):
        obj = dict(pairs)
        require(len(obj) == len(pairs), "duplicate JSON key")
        return obj

    def invalid(_):
        raise ValueError("nonfinite JSON value")

    return json.loads(data, object_pairs_hook=unique, parse_constant=invalid)


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"), allow_nan=False)


def desktop_record(desktop, pin):
    require(pin == DESKTOP_PIN, "expected the signed-off desktop run07 event pin")
    result = load_desktop().verify(desktop, pin)
    require(result["site"] == SITE_PIN, "site pin")
    raw = (desktop / "events.jsonl").read_bytes()
    require(sha256(raw).hexdigest() == pin, "desktop event drift")
    rows = [document(line) for line in raw.splitlines()]
    names = {"/" + name[5:]: h for name, h in rows[2]["files"].items() if name.startswith("site/")}
    names.update({"/packages/" + name: h for name, h in rows[10]["files"].items()})
    return result, names, [row["report"] for row in rows if row["action"] == "browser"]


def number(value):
    return type(value) in (int, float) and math.isfinite(value)


def clock_bounds(before, after):
    # The device-host offset lies between device-end and device-begin. Take
    # the outer bounds across both groups with 25 ms extra margin per side.
    offsets = []
    for group in (before, after):
        require(len(group) == 3, "missing clock calibration")
        for sample in group:
            begin, phone, end = sample
            require(all(type(v) is int and v > 0 for v in sample) and 0 < end - begin < 750_000_000,
                    "invalid phone clock sample")
            offsets.extend((phone - end, phone - begin))
    lo, hi = min(offsets) - 25_000_000, max(offsets) + 25_000_000
    require(hi - lo < 1_000_000_000, "device clock drift")
    return lo, hi


def check_gap(closed, reopening, report, bounds):
    gap = reopening["tickNs"] - closed["tickNs"]
    require(gap >= 20_000_000_000 and abs((reopening["timeNs"] - closed["timeNs"]) - gap) < 100_000_000,
            "short outage or host clock jump")
    frame = report["receipt"]
    before, after = report["failures"]
    require(frame["transfer"] == 0 and all(set(p) == {"failure", "wallMs"} and
            p["failure"] in ("TypeError", "TimeoutError") for p in (before, after)), "offline network")
    start, end = frame["navigationMs"], report["offlineEnd"]
    require(all(number(t) for t in (start, end, before["wallMs"], after["wallMs"], frame["wallMs"])) and
            start <= before["wallMs"] < frame["wallMs"] <= after["wallMs"] <= end, "offline probe order")
    low, high = bounds
    require(closed["timeNs"] < start * 1e6 - high and end * 1e6 - low < reopening["timeNs"],
            "offline navigation outside calibrated outage")
    return dict(stopNs=gap, offsetNs=[low, high], navigationAfterStopMs=(start * 1e6 - high - closed["timeNs"]) / 1e6,
                finishBeforeRestartMs=(reopening["timeNs"] - (end * 1e6 - low)) / 1e6)


def stable_fields(report):
    """Retain deterministic business, identity, generation and rejection fields."""
    data = copy.deepcopy(report)
    if data["event"] == "first":
        del data["browser"], data["platform"]
    if data["event"] == "offline":
        del data["offlineEnd"], data["failures"]
    for field in ("receipt", "rival"):
        if field in data:
            receipt = data[field]
            for key in ("heap", "transfer", "navigationMs", "wallMs", "startMs"):
                del receipt[key]
            receipt["attempt"] = receipt["attempt"] is not None
            del receipt["result"]["instance"], receipt["result"]["frameMs"]
    if "second" in data:
        del data["second"]["instance"], data["second"]["frameMs"]
    return canonical(data)


def check_reports(reports, reference):
    require(tuple(r["event"] for r in reports) == ORDER, "WebView report sequence")
    first = reports[0]
    ua = first["browser"]
    require(first["platform"].startswith("Linux") and "Android" in ua and "Headless" not in ua and
            re.search(r";\s*wv\b", ua) and re.search(r"\bChrome/\d+", ua), "Android System WebView required")
    require([stable_fields(r) for r in reports] == [stable_fields(r) for r in reference],
            "business, identity or selection differs from run07")
    launches = [r[k] for r in reports for k in ("receipt", "rival") if k in r]
    original = [r[k] for r in reference for k in ("receipt", "rival") if k in r]
    past = {r["result"]["instance"] for r in original} | {r["attempt"] for r in original}
    instances, attempts = set(), set()
    previous = 0
    for launch in launches:
        instance, attempt = launch["result"]["instance"], launch["attempt"]
        require(str(UUID(instance)) == instance and UUID(instance).version == 4 and instance not in past,
                "execution identity")
        instances.add(instance)
        if attempt is not None:
            require(str(UUID(attempt)) == attempt and UUID(attempt).version == 4 and attempt not in past,
                    "attempt identity")
            attempts.add(attempt)
        require(type(launch["heap"]) is int and 0 < launch["heap"] <= 2**32 and launch["heap"] % 65536 == 0 and
                type(launch["transfer"]) is int and launch["transfer"] >= 0 and number(launch["startMs"]) and
                0 <= launch["startMs"] < 180000, "runtime metrics")
        require(number(launch["navigationMs"]) and type(launch["wallMs"]) is int and
                previous <= launch["navigationMs"] <= launch["wallMs"], "navigation sequence")
        previous = launch["wallMs"]
    second = reports[1]["second"]
    require(second["instance"] == first["receipt"]["result"]["instance"], "A replaced before restart")
    require(len(instances) == 9 and len(attempts) == 3 and not instances & attempts, "reused runtime or attempt")
    frames = [r["result"] for r in launches] + [second]
    require(all(number(f["frameMs"]) and 0 <= f["frameMs"] < 180000 for f in frames), "frame duration")
    return dict(browser=ua, instances=len(instances), frames=len(frames),
                versions=[r["version"] for r in launches], firstMs=[r["startMs"] for r in launches],
                wasmHeap=[r["heap"] for r in launches], frameMs=[f["frameMs"] for f in frames])


def offered(path, phase):
    group = path.removeprefix("/packages/").split("/")[0]
    return group in {1: ("B", "Wrong", "old.dll"), 2: ("B", "B2"), 5: ("B3",), 7: ("B4",)}.get(phase, ())


def check_http(rows, files):
    expected = []
    phase = 0
    active = False
    initial, packages = set(), set()
    for row in rows:
        action = row["action"]
        if action == "launch" or (action == "bound" and phase == 4):
            active = True
        if action in ("closed", "removed"):
            active = False
        if action == "report":
            phase += 1
        if action == "absent":
            require(active and row["path"] == "/favicon.ico" and row["status"] == 404, "unexpected missing file")
            continue
        if action != "get":
            expected.append(action)
            continue
        path = row["path"]
        require(active and path in files and files[path] == row["sha256"], "unexpected response")
        if path.startswith("/packages/"):
            require(offered(path, phase), "package delivered out of order")
            packages.add((phase, path))
        elif phase == 0:
            initial.add(path)
    require(expected == ["frozen", "device", "bound", "vacant", "mapped", "clockBefore", "launch",
                         *["report"] * 4, "closed", "reopen", "bound", "ping", *["report"] * 5,
                         "clockAfter", "owned", "removed", "released"], "listener, receipt or cleanup sequence")
    require(initial == {p for p in files if not p.startswith("/packages/")}, "incomplete fresh site")
    require(packages == {(n, p) for p in files if p.startswith("/packages/") for n in (1, 2, 5, 7)
                         if offered(p, n)}, "incomplete deliveries")


def validate(rows, files, reference, shell):
    check_http(rows, files)
    markers = {row["action"]: row for row in rows}
    for prev, row in zip(rows, rows[1:]):
        require(row["tickNs"] >= prev["tickNs"] and row["timeNs"] >= prev["timeNs"], "clock order")
    require(markers["device"]["identity"] == DEVICE, "wrong target")
    require(shell["port"] == PHONE and shell["buildPin"] == rows[0]["buildPin"] and
            shell["urlSha256"] == markers["launch"]["urlSha256"] and
            re.fullmatch("[0-9a-f]{64}", shell["urlSha256"]), "shell identity")
    require(shell["cleanup"] is True and shell["windows"] == 2 and
            all(shell["provider"][key] for key in ("package", "version", "code")), "shell lifecycle")
    for row in rows:
        if row["action"] in ("closed", "reopen", "bound", "released"):
            require(row["host"] == HOST and row["address"] == "127.0.0.1", "host endpoint")
        if row["action"] in ("vacant", "mapped", "owned", "removed"):
            present = row["action"] in ("mapped", "owned")
            require(row["phone"] == PHONE and row["destination"] == (HOST if present else None),
                    "reverse mapping identity")
    reports = [row["report"] for row in rows if row["action"] == "report"]
    metrics = check_reports(reports, reference)
    closed = markers["closed"]
    require(closed["reserved"] is True, "port not reserved during outage")
    moments = shell["moments"]
    require(markers["launch"]["tickNs"] <= moments["prepared"] <= moments["installed"] <=
            moments["launched"] <= closed["tickNs"] < markers["report"]["tickNs"] <=
            markers["clockAfter"]["tickNs"] <= moments["finished"] <= moments["removed"] <=
            moments["absent"] <= markers["owned"]["tickNs"], "shell outside the observed session")
    pre, post = (markers[key]["samples"] for key in ("clockBefore", "clockAfter"))
    bounds = clock_bounds(pre, post)
    for group, earliest, latest in ((pre, markers["mapped"], markers["clockBefore"]),
                                    (post, markers["report"], markers["clockAfter"])):
        previous = earliest["timeNs"]
        for begin, _, end in group:
            require(previous <= begin < end <= latest["timeNs"], "misplaced calibration")
            previous = end
    for row in rows:
        if row["action"] != "report":
            continue
        for field in ("receipt", "rival"):
            if field not in row["report"]:
                continue
            receipt = row["report"][field]
            require(markers["launch"]["timeNs"] <= receipt["navigationMs"] * 1e6 - bounds[0] and
                    receipt["wallMs"] * 1e6 - bounds[1] <= row["timeNs"], "stale or future frame")
    metrics["outage"] = check_gap(closed, markers["reopen"], reports[4], bounds)
    return metrics


def reconstruct(out, desktop, desktop_pin):
    original, files, reference = desktop_record(desktop, desktop_pin)
    raw = (out / "events.jsonl").read_bytes()
    rows = [document(line) for line in raw.splitlines()]
    require(rows and rows[0]["desktopPin"] == desktop_pin and rows[0]["site"] == SITE_PIN and
            rows[0]["sources"] == sources(), "changed source or desktop run")
    shell = sibling("shell_apk").verify_session(out / "shell")
    metrics = validate(rows, files, reference, shell)
    return dict(task="RFPORT-04-REDMI", target="Android System WebView", device=DEVICE, desktopPin=desktop_pin,
                events=sha256(raw).hexdigest(), site=SITE_PIN, host=original["host"], wasm=original["wasm"],
                modules=original["modules"], siteBytes=original["siteBytes"], updateBytes=original["updateBytes"],
                shell=shell, androidChrome="unmeasured", iosSafari="unmeasured", distribution="unassessed", **metrics)


def verify(out, pin, desktop, desktop_pin):
    """Verify on disk only. pin identifies the original summary.json readback."""
    out, desktop = Path(out), Path(desktop)
    raw = (out / "summary.json").read_bytes()
    require(sha256(raw).hexdigest() == pin, "summary pin")
    report = reconstruct(out, desktop, desktop_pin)
    require(canonical(report) == canonical(document(raw)), "summary differs from evidence")
    return report


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--desktop", type=Path, required=True)
    parser.add_argument("--desktop-pin", required=True)
    print(json.dumps(verify(**vars(parser.parse_args())), indent=2))
