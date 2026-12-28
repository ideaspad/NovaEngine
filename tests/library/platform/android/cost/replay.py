"""Offline, independently pinned replay of one supplementary Android cost capture."""
from __future__ import annotations

import argparse
import json
import math
from pathlib import Path
import re
import shlex
import sys

# Use the same APK, log, and capture checks as the other Android offline tools.
_ANDROID = str(Path(__file__).resolve().parents[1])
if _ANDROID not in sys.path:
    sys.path.insert(0, _ANDROID)
import check_device_matrix as device_check

_PENDING = 2**63 - 1
_QUERIES = ("pidA", "layersA", "latencyA", "battery", "display", "meminfo", "latencyB", "layersB", "pidB")
_HOT = "Warning: Activity not started, its current task has been brought to the front"


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def unique(matches, label):
    require(len(matches) == 1, f"expected one {label}")
    return matches[0]


def intervals(text):
    """Only adjacent second-column samples from one layer and one dump can form a pair."""
    lines = text.strip().splitlines()
    require(lines and re.fullmatch(r"[0-9]+", lines[0]) and 0 < int(lines[0]) < _PENDING, "invalid period (ns)")
    first = last = previous = None
    gaps = []
    invalid = duplicates = 0
    for line in lines[1:]:
        fields = line.split()
        if fields:
            require(len(fields) == 3 and all(re.fullmatch(r"[0-9]+", x) and int(x) <= _PENDING for x in fields),
                    "malformed latency row")
        point = int(fields[1]) if fields else 0
        if point in (0, _PENDING):
            previous = None
            invalid += 1
            continue
        require(last is None or point >= last, "present timestamps regressed")
        if previous is not None:
            if point == previous:
                duplicates += 1
            else:
                gaps.append(point - previous)
        first = first or point
        previous = last = point
    ordered = sorted(gaps)
    n = len(gaps)
    # One-based nearest rank ceil(q*n/100), reported in milliseconds.
    stats = {name: ordered[(q * n - 1) // 100] / 1_000_000 if n else None
             for name, q in (("p50", 50), ("p95", 95), ("p99", 99), ("max", 100))}
    return {"refreshPeriodNs": int(lines[0]), "firstPresentNs": first, "lastPresentNs": last,
            "missingRows": invalid, "duplicateAdjacentRows": duplicates, "intervalsNs": gaps,
            "intervalMs": {"n": n, **stats}}


def launch(text, component, resume):
    package, activity = component.split("/")
    aliases = {component}
    if activity.startswith(package + "."):
        aliases.add(package + "/" + activity[len(package):])
    lines = text.strip().splitlines()
    state = "HOT" if resume else "COLD"
    expected = ([_HOT] if resume else []) + ["Status: ok", "LaunchState: " + state]
    require(len(lines) == len(expected) + 5 and lines[1:-4] == expected and lines[-1] == "Complete",
            "unexpected am state or warning")
    intent = re.fullmatch(r"Starting: Intent \{ (?:flg=0x20000000 )?cmp=(\S+) \}", lines[0])
    require(intent and intent[1] in aliases and lines[-4] in {"Activity: " + alias for alias in aliases},
            "wrong am component")
    times = re.fullmatch(r"TotalTime: ([0-9]+)\nWaitTime: ([0-9]+)", "\n".join(lines[-3:-1]))
    require(times, "invalid am time")
    return {"component": component, "launchState": state, "totalTimeMs": int(times[1]), "waitTimeMs": int(times[2])}


def memory(text, pid, package):
    header = f"** MEMINFO in pid {pid} [{package}] **"
    require(header in text.splitlines() and text.count("MEMINFO in pid") == 1 and
            "Pss(KB)" in text and "Rss(KB)" in text, "meminfo identity or units")
    row = unique(re.findall(r"(?m)^[ \t]*TOTAL PSS:[ \t]+([0-9]+)[ \t]+TOTAL RSS:[ \t]+([0-9]+)"
                            r"(?:[ \t]+TOTAL SWAP PSS:[ \t]+[0-9]+)?[ \t]*$", text), "memory totals")
    require(text.count("TOTAL PSS:") == text.count("TOTAL RSS:") == 1 and min(map(int, row)) > 0,
            "missing or ambiguous process memory")
    return {"process": package, "pid": pid, "pssKiB": int(row[0]), "rssKiB": int(row[1])}


def display(text):
    """Keep mode frequency and render rate separate. SF mode IDs use a different namespace."""
    panel = unique([l.strip() for l in text.splitlines() if l.strip().startswith("DisplayDeviceInfo{")], "panel")
    require(", type INTERNAL," in panel and panel.endswith("}"), "not an internal display")
    uid = unique(re.findall(r'\buniqueId="(local:[0-9]+)"', panel), "display ID")
    mode = unique(re.findall(r"\bmodeId ([0-9]+),", panel), "mode ID")
    require([mode] == re.findall(r"(?m)^[ \t]*mActiveModeId=([0-9]+)[ \t]*$", text), "active mode mismatch")
    number = r"([0-9]+(?:\.[0-9]+)?)"
    selected = re.findall(r"\{id=" + mode + r", width=[0-9]+, height=[0-9]+, fps=" + number + r"[,}]", panel)
    fps = float(unique(selected, "matching mode frequency"))
    render = float(unique(re.findall(r"\brenderFrameRate " + number + ",", panel), "render rate"))
    active = re.findall(r"(?m)^[ \t]*mActiveRenderFrameRate=" + number + r"[ \t]*$", text)
    sf = re.findall(r"(?m)^[ \t]*mActiveSfDisplayMode=DisplayMode\{[^{}\n]*\brefreshRate=" + number + ",", text)
    require(math.isfinite(fps) and math.isfinite(render) and 0 < fps == float(unique(sf, "SF rate")) and 0 < render == float(unique(active, "active rate")),
            "display rate mismatch")
    return {"uniqueId": uid, "modeId": int(mode), "modeFpsHz": fps, "renderFrameRateHz": render}


def matches(record, values, label):
    require(device_check.canonical({k: record[k] for k in values}) == device_check.canonical(values),
            f"{label} differs from source")


def check_window(row, pid, uid):
    attempts = row["beforeWindow"]
    require(len(attempts) >= 2 and attempts[-1] == row["windowA"], "missing stable window")
    target = unique(row["windowA"]["windows"], "app window")
    snapshots = (attempts[-2], row["windowA"], row["windowB"])
    a, b, c = (device_check.device._device_ns(s["time"]) for s in snapshots)
    require(a < b < c, "unordered window observations")
    for snapshot in snapshots:
        require(snapshot["focused"] is True and snapshot["splash"] is False
                and snapshot["windows"] == [target], "window changed")
    matches(target, {"pid": pid, "uid": uid, "enabled": True}, "window owner")
    matches(row, {"pid": pid, "uid": uid, "verifiedWindow": True, "verifiedLayer": True}, "shot")
    return target["id"]


def shot(label, row, raw, pid, uid, component):
    package = component.split("/")[0]
    window = check_window(row, pid, uid)
    surface = row["surface"]
    names = [c["name"] for c in row["calls"]]
    require(names == list(_QUERIES) and all(c["code"] == 0 for c in row["calls"]), "missing or failed query")
    commands = {c["name"]: c["command"] for c in row["calls"]}
    require(commands["meminfo"] == f"dumpsys meminfo -s {pid}", "wrong meminfo PID")
    require(commands["display"].startswith("dumpsys display "), "wrong display query")
    native = not row["event"]["managed"]
    base = component if native else f"SurfaceView[{component}](BLAST)"
    require(not native or surface == f"{component}#{window}", "native window ID mismatch")
    pattern = re.escape(base) + r"#[0-9]+"
    for key in "AB":
        require(commands["pid" + key] == "pidof " + package and raw["pid" + key].strip() == str(pid),
                "PID changed")
        found = [name for name in raw["layers" + key].splitlines() if re.fullmatch(pattern, name)]
        require(found == [surface] and commands["latency" + key] ==
                "dumpsys SurfaceFlinger --latency " + shlex.quote(surface), "wrong target layer")
    mem = memory(raw["meminfo"], pid, package)
    rates = display(raw["display"])
    matches(row["memory"], mem, "memory")
    matches(row["display"], rates, "display")
    result = {"label": label, "memory": mem, "display": rates, "uid": uid, "window": window, "surface": surface}
    for key in ("latencyA", "latencyB"):
        observed = intervals(raw[key])
        missing = observed.pop("missingRows")
        matches(row[key], dict(observed, surface=surface, available=bool(observed["intervalsNs"])), key)
        require(len(row[key]["invalidRows"]) == missing, "missing-row count differs")
        result[key] = dict(observed, missingRows=missing)
    return result


def replay(run: Path, after_pin: str, package: Path, receipt_pin: str) -> dict:
    after = device_check.load_json(run / "after.json", after_pin)
    require(all(after[k] is True for k in ("driverPassed", "unchanged", "toolsStable", "receiptStable",
                                         "cleanUninstall", "restored")), "incomplete supplementary run")
    files = after["files"]

    def load(name):
        return device_check.load_json(run / name, files[name])

    def output(name):
        raw = device_check.read_pinned(run / name, files[name])
        return raw.decode("utf-8").replace("\r\r\n", "\n").replace("\r\n", "\n")

    before, report, obs = load("before.json"), load("device.json"), load("observations.json")
    pin = device_check.device.pin_package(package, receipt_pin)
    require(before["receipt"] == receipt_pin and before["apk"] == pin["apkSha256"] and
            before["serial"] == report["device"]["serial"] and before["state"] == after["state"],
            "different APK or device")
    texts = {f"am-{i}.txt" for i in (1, 2, 3)}
    texts.update(f"shot-{i}-{key}.txt" for i in (1, 2, 3) for key in _QUERIES)
    require(set(files) == texts | {"before.json", "device.json", "observations.json", "scoped.txt"} and
            obs["files"] == {k: files[k] for k in texts} and not obs["unavailable"], "unsealed observations")
    raw = device_check.read_pinned(run / "scoped.txt", files["scoped.txt"])
    device_check.replay(report, raw, pin, files["scoped.txt"])
    text = raw.decode("utf-8")
    parsed = device_check.device.parse_logcat(text)
    pids, _, _ = device_check.check_launches(text, parsed, report["vulkan"])
    capture = report["capture"]
    steps = [m for m in capture["steps"] if m["step"] in ("first red present", "recovered present")]
    require([s["step"] for s in steps] == ["first red present", "recovered present", "first red present"]
            and len(obs["samples"]) == len(obs["starts"]) == 3, "need three shots")
    component = pin["component"]
    shots = []
    last = None
    for i, (start, row, mark) in enumerate(zip(obs["starts"], obs["samples"], steps), 1):
        label = f"shot-{i}"
        pid = pids[int(i == 3)]
        matches(start, {"label": f"am-{i}", "component": component}, "start")
        matches(row, {"label": label, "activity": component, "step": mark["step"],
                      "event": parsed["androidEvents"][mark["eventIndex"]]}, "app event")
        am = launch(output(f"am-{i}.txt"), component, i == 2)
        matches(start["stats"], am, "am")
        rows = {k: output(f"{label}-{k}.txt") for k in _QUERIES}
        result = shot(label, row, rows, pid, capture["installed"]["uid"], component)
        for name in ("latencyA", "latencyB"):
            window = result[name]
            if window["firstPresentNs"] is not None:
                require(last is None or last < window["firstPresentNs"], "overlapping latency windows")
                last = window["lastPresentNs"]
        shots.append(dict(result, am=am))
    require(len({s["display"]["uniqueId"] for s in shots}) == 1 and
            len({s["surface"] for s in shots}) == 3, "panel changed or layer reused")
    return {"scope": "supplementary_observations_only", "afterPin": after_pin, "receiptPin": receipt_pin,
            "apkSha256": pin["apkSha256"], "buildId": pin["receipt"]["buildId"], "shots": shots}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--run", type=Path, required=True)
    parser.add_argument("--after-pin", required=True)
    parser.add_argument("--package", type=Path, required=True)
    parser.add_argument("--receipt-pin", required=True)
    try:
        print(json.dumps(replay(**vars(parser.parse_args())), allow_nan=False, indent=2))
    except (ValueError, OSError, KeyError, TypeError, IndexError, RuntimeError) as exc:
        parser.error(str(exc))


if __name__ == "__main__":
    main()
