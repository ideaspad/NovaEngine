"""Measure DXGI desktop update timestamps attributed to an unobscured Starport client."""
from __future__ import annotations

import argparse
import ctypes as c
import json
from pathlib import Path
import sys
from threading import Event, Thread
from time import perf_counter_ns


HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / "display_timing"))
from display_timing import PLAYER_SCHEMA, digest, distribution, require, save, suspensions, verify_profile
import output_dxgi as dxgi


KEYS = ("pid", "hwnd", "healthPin", "exePin", "size", "canvas", "origin", "divisor")
REASONS = ("partial", "coalesced", "boundary", "protected", "pointer", "accumulated",
           "stale", "move", "suspend", "outside")


def region(client, rects):
    """Accept only an exact update of the full client, with no crossing dirty rectangle."""
    if rects is None:
        return "move"
    left, top, right, bottom = client
    found = False
    for x, y, r, b in rects:
        require(x < r and y < b, "empty dirty rectangle")
        if r <= left or x >= right or b <= top or y >= bottom:
            continue
        if (x, y, r, b) != client:
            return "partial" if left <= x and top <= y and r <= right and b <= bottom else "boundary"
        require(not found, "duplicate client rectangle")
        found = True
    return "client" if found else "outside"


def classify(stream, info, client, before, after, frequency):
    if info.present == 0:
        return "pointer"
    stamp = info.present * 10**9 // frequency
    require(0 < stamp <= after, "output QPC mismatch")
    if info.accumulated != 1:
        return "accumulated"
    if info.protected:
        return "protected"
    if info.coalesced:
        return "coalesced"
    if info.mouse or info.shape:
        return "pointer"
    if stamp < before:
        return "stale"
    return region(client, dxgi.dirty(stream, info.metadata))


def planned_pause(window):
    steps = window.trace["steps"]
    if not steps:
        return False
    last = steps[-1]
    return last["op"] == "minimize" or (last["op"] == "restore" and "time" not in last)


def visible(window):
    if planned_pause(window):
        return False
    try:
        window._visible()
    except (ValueError, OSError):
        if planned_pause(window):
            return False
        raise
    return True


def observe(window, stop, ready, raw):
    api = window._api
    old = None
    try:
        old = api.awareness(-4)
        require(old, "DPI context unavailable")
        window._visible()
        x, y = window._origin
        w, h = window.size
        with dxgi.duplicate((x, y, x + w, y + h)) as (stream, client):
            raw["client"] = client
            raw["startNs"] = perf_counter_ns()
            group = 0
            paused = False
            while not stop.is_set():
                if not visible(window):
                    if not paused:
                        raw["excluded"]["suspend"] += 1
                        group += 1
                        paused = True
                    stop.wait(.005)
                    continue
                paused = False
                before = perf_counter_ns()
                with dxgi.acquire(stream) as frame:
                    if stop.is_set():
                        break
                    if frame is None:
                        continue
                    if not visible(window):
                        group += 1
                        raw["excluded"]["suspend"] += 1
                        paused = True
                        continue
                    info, after = frame
                    reason = classify(stream, info, client, before, after, raw["frequency"])
                    if reason == "client":
                        raw["frames"].append([group, before, info.present, after])
                        ready.set()
                    else:
                        raw["excluded"][reason] += 1
                        if reason != "outside" and not (reason == "pointer" and not info.present):
                            group += 1
    except Exception as exc:
        raw["error"] = str(exc)
    finally:
        if old:
            api.awareness(old)
        raw["endNs"] = perf_counter_ns()
        ready.set()


def window_summary(frames, begin, end, pauses):
    selected = [(g, t) for g, t in frames if begin <= t <= end]
    gaps = [b - a for (gx, a), (gy, b) in zip(selected, selected[1:])
            if gx == gy and all(b < start or a > stop for start, stop in pauses)]
    return dict(samples=len(selected), intervals=len(gaps), excludedPairs=max(0, len(selected)-1-len(gaps)),
                spanMs=(end - begin) / 1e6,
                headMs=(selected[0][1] - begin) / 1e6 if selected else None,
                tailMs=(end - selected[-1][1]) / 1e6 if selected else None,
                observedMs=sum(gaps) / 1e6, outputUpdate=distribution(gaps))


def report(out, capture, *, profile="pack"):
    raw_bytes = (Path(out) / "output.json").read_bytes()
    trace_bytes = Path(capture).read_bytes()
    raw = json.loads(raw_bytes)
    trace = json.loads(trace_bytes)
    verify_profile(trace, profile, raw)
    require(trace["ok"] and trace["exitCode"] == 0 and trace["closeRequested"] and trace["health"]["pid"] == trace["pid"]
            and trace["health"]["application"] == "starport" and Path(trace["argv"][0]).name.lower() == "starport.exe",
            "expected successful Starport player")
    require(all(raw[key] == trace[key] for key in KEYS), "wrong player or client")
    require(raw["frequency"] > 0 and set(raw["excluded"]) == set(REASONS)
            and all(type(value) is int and value >= 0 for value in raw["excluded"].values()), "bad metadata")
    begin, end = raw.get("startNs", raw["initNs"]), raw["endNs"]
    require(round(trace["ready"] * 1e9) <= raw["initNs"] <= begin < end <= round(trace["closeTime"] * 1e9),
            "capture outside player lifetime")
    require(("client" in raw and "startNs" in raw) or (raw.get("error") and not raw["frames"]),
            "missing output region")
    if "client" in raw:
        x, y, r, b = raw["client"]
        require(0 <= x < r and 0 <= y < b and [r-x, b-y] == trace["size"], "unexpected client region")
    samples = []
    previous, group = begin, 0
    for index, before, qpc, after in raw["frames"]:
        stamp = qpc * 10**9 // raw["frequency"]
        require(type(index) is int and index >= group and previous <= before <= stamp <= after <= end
                and (not samples or samples[-1][1] < stamp), "invalid frame sequence or QPC")
        samples.append((index, stamp))
        previous, group = after, index
    pauses = suspensions(trace)
    measured = window_summary(samples, begin, end, pauses)
    names = [s["name"] for s in trace["steps"]]
    matched = None
    if names.count("zh-down") == names.count("settled") == 1:
        first = round(trace["steps"][names.index("zh-down")]["start"] * 1e9)
        last = trace["steps"][names.index("settled")]["observedNs"]
        require(first < last, "reversed actions")
        matched = window_summary(samples, first, last, pauses)
    extra = dict(profile=profile, playerSchema=trace["schema"]) if profile == "preview" else {}
    return dict(schema="nova.player.output.v1", pid=trace["pid"], hwnd=trace["hwnd"],
                version=trace["health"]["version"], size=trace["size"], divisor=trace["divisor"],
                outputPin=digest(raw_bytes), capturePin=digest(trace_bytes),
                excluded=raw["excluded"], error=raw.get("error"), physicalDisplay=None,
                measured=measured, matched=matched, suspensionsNs=pauses, **extra)


class OutputTiming:
    """Create with a ready Window, stop before WM_CLOSE, finish after capture.json."""
    def __init__(self, window, out, *, profile="pack"):
        verify_profile(window.trace, profile)
        self.profile = profile
        window._visible()
        self.window = window
        require(window.trace["health"]["application"] == "starport"
                and window.trace["health"]["pid"] == window.pid == window._child.pid
                and window._lookup() == window.hwnd, "expected own Starport player")
        self.out = Path(out).resolve()
        require(not self.out.is_relative_to(window.work) and not self.out.is_relative_to(window.app)
                and not any((p / ".git").exists() for p in self.out.parents), "expected external output")
        self.out.mkdir(parents=True, exist_ok=False)
        frequency = c.c_int64()
        require(c.WinDLL("kernel32").QueryPerformanceFrequency(c.byref(frequency)), "missing QPC")
        self.raw = {k: window.trace[k] for k in KEYS}
        if profile == "preview":
            self.raw["profile"] = profile
        self.raw.update(frequency=frequency.value, initNs=perf_counter_ns(), frames=[],
                        excluded=dict.fromkeys(REASONS, 0))
        self.stop = Event()
        ready = Event()
        self.thread = Thread(target=observe, args=(window, self.stop, ready, self.raw), daemon=True)
        self.thread.start()
        ready.wait(1.5)

    def stop_sampling(self):
        self.stop.set()
        self.thread.join(3)
        require(not self.thread.is_alive(), "DXGI observer did not stop")

    def finish(self):
        self.stop_sampling()
        save(self.out / "output.json", self.raw)
        result = report(self.out, self.window.work / "capture.json", profile=self.profile)
        save(self.out / "report.json", result)
        return {**result, "pin": digest((self.out / "report.json").read_bytes())}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--capture", required=True, type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--profile", choices=PLAYER_SCHEMA, default="pack")
    args = parser.parse_args()
    stored = (args.out / "report.json").read_bytes()
    require(digest(stored) == args.pin, "bad report pin")
    data = report(args.out, args.capture, profile=args.profile)
    require(data == json.loads(stored), "output evidence differs")
    print(json.dumps(data, indent=2))
