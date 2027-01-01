"""Observe one foreground Nova player. No control over the application or its display."""
from __future__ import annotations

import argparse
from contextlib import ExitStack
import csv
import ctypes as c
from hashlib import sha256
from io import StringIO
import json
import math
from pathlib import Path
import struct
import subprocess
import sys
from threading import Event, Thread
from time import perf_counter_ns
import traceback
from uuid import uuid4

# Intel's signed portable executable, not the installer or service.
PRESENTMON = "809c339627136cb618b1c702a330045614d90bed42a9a4c74f0d817d8142845a"
PLAYER_SCHEMA = {"pack": "nova.play.player.v1", "preview": "nova.play.realtime-preview.v1"}


def require(condition, details):
    if not condition:
        raise ValueError(details)


def verify_profile(trace, profile, observer=None):
    """Opt in explicitly to a normal zero-argument PreviewWindow on live and replay paths."""
    require(profile in PLAYER_SCHEMA and trace.get("schema") == PLAYER_SCHEMA[profile]
            and trace.get("profile") == trace.get("health", {}).get("profile") == profile,
            "player profile or schema mismatch")
    argv = trace.get("argv")
    require(isinstance(argv, list) and len(argv) == 1 and isinstance(argv[0], str)
            and Path(argv[0]).name.lower() == trace["health"]["application"] + ".exe",
            "expected zero-argument player")
    if observer is not None:
        # Original pack recordings have no profile field. They remain pack-only.
        require(observer.get("profile", "pack") == profile, "different observer profile")


def digest(raw):
    return sha256(raw).hexdigest()


def save(path, data):
    with path.open("x", encoding="utf-8", newline="\n") as stream:
        json.dump(data, stream, allow_nan=False, indent=2)
        stream.write("\n")


def distribution(ns):
    if not ns:
        return None
    times = sorted(ns)
    require(times[0] > 0, "nonpositive interval")
    return {"intervals": len(times), "maxMs": times[-1] / 1e6,
            **{f"p{p}Ms": times[(p * len(times) - 1) // 100] / 1e6 for p in (50, 95, 99)},
            "over16_67ms": sum(t > 16670000 for t in times),
            "over33_33ms": sum(t > 33330000 for t in times)}


def intervals(stamps):
    return [b - a for a, b in zip(stamps, stamps[1:])]


def suspensions(trace):
    pauses, start = [], None
    for step in trace.get("steps", []):
        if step["op"] == "minimize":
            require(start is None and step["minimized"] and not step["foreground"], "bad minimize")
            start = round(step["start"] * 1e9)
        elif step["op"] == "restore":
            end = round(step["time"] * 1e9)
            require(start is not None and start < end and not step["minimized"] and step["foreground"],
                    "bad restore")
            pauses.append([start, end])
            start = None
    require(start is None, "missing restore")
    return pauses


def foreground(stamps, pauses):
    return distribution([b - a for a, b in zip(stamps, stamps[1:])
                         if all(b < start or a > end for start, end in pauses)])


def interrupted(samples, pauses, close_ns):
    return (samples.get("interrupted", False) or samples.get("interruptNs", close_ns) < close_ns
            or any(t < close_ns and not any(a <= t <= b for a, b in pauses)
                   for t in samples.get("focusLostNs", [])))


def read_csv(raw, trace, frequency, start_ns):
    """PresentMon 2.6.1 --v1_metrics --qpc_time. One visible swap chain only."""
    reader = csv.DictReader(StringIO(raw.decode("utf-8-sig")))
    fields = reader.fieldnames or []
    needed = {"Application", "ProcessID", "SwapChainAddress", "Runtime", "Dropped", "QPCTime",
              "msUntilDisplayed", "PresentMode"}
    require(len(set(fields)) == len(fields) and needed <= set(fields), "expected PresentMon v1 QPC columns")
    exe = Path(trace["argv"][0]).name.lower()
    modes, chains = {}, set()
    calls, displays = [], []
    dropped = unknown = tail = 0
    close_ns = round(trace["closeTime"] * 1e9)
    for row in reader:
        require(None not in row and None not in row.values() and int(row["ProcessID"]) == trace["pid"]
                and row["Application"].lower() == exe, "row from another process or partial CSV")
        require(row["Runtime"] == "DXGI" and row["Dropped"] in ("0", "1"), "unknown presentation")
        stamp = int(row["QPCTime"]) * 1_000_000_000 // frequency
        require(start_ns <= stamp <= round(trace["end"] * 1e9), "row outside process interval")
        if stamp >= close_ns:
            tail += 1
            continue
        chains.add(int(row["SwapChainAddress"], 16))
        require(len(chains) == 1 and 0 not in chains, "multiple or missing swap chains")
        calls.append(stamp)
        mode = row["PresentMode"]
        modes[mode] = modes.get(mode, 0) + 1
        if row["Dropped"] == "1":
            dropped += 1
            continue
        wait = float(row["msUntilDisplayed"])
        require(math.isfinite(wait) and wait >= 0, "invalid display latency")
        if wait == 0 or not mode or "unknown" in mode.lower():
            unknown += 1
            continue
        displays.append(stamp + round(wait * 1e6))
    require(len(calls) >= 2, "no complete Present interval")
    # A scaled Nova client uses a hidden DXGI window and SetDIBitsToDevice.
    # Its backing swap chain is never proof of the visible game's timing.
    display = None
    if trace["divisor"] == 1 and not unknown:
        display = distribution(intervals(displays))
    extra = {}
    if pauses := suspensions(trace):
        extra = dict(foregroundPresentCall=foreground(calls, pauses),
                     foregroundOsDisplay=foreground(displays, pauses) if display else None)
    return dict(rows=len(calls), tailRows=tail, modes=modes, dropped=dropped, unknown=unknown,
                swapChain=hex(next(iter(chains))), presentCall=distribution(intervals(calls)),
                firstPresentNs=calls[0], lastPresentNs=calls[-1], osDisplay=display, **extra)


def observe_scaled(window, stop, samples):
    """Sample only this HWND's client after DWM sync. Never read the desktop DC."""
    api, hwnd, pid = window._api, window.hwnd, window.pid
    width, height = window.size
    bits = c.c_void_p()
    header = struct.pack("<IiiHHIIiiII", 40, width, -height, 1, 32, 0, 0, 0, 0, 0, 0)
    try:
        with ExitStack() as stack:
            old = api.awareness(-4)
            require(old, "DPI context")
            stack.callback(api.awareness, old)
            require(api.owned(hwnd, pid), "window ended before observation")
            source = api.dc(hwnd)
            require(source, "GetDC")
            stack.callback(api.release, hwnd, source)
            memory = api.create(source)
            require(memory, "CreateCompatibleDC")
            stack.callback(api.close_dc, memory)
            image = api.bitmap(source, header, 0, c.byref(bits), None, 0)
            require(image and bits.value, "CreateDIBSection")
            stack.callback(api.delete, image)
            prior = api.select(memory, image)
            require(prior, "SelectObject")
            stack.callback(api.select, memory, prior)
            pixels = (c.c_ubyte * (width * height * 4)).from_address(bits.value)
            paused = False
            while not stop.is_set() and window._child.poll() is None and api.owned(hwnd, pid):
                require(api.flush() == 0, "DwmFlush")
                if not api.owned(hwnd, pid) or window._child.poll() is not None:
                    break
                if not api.visible(hwnd) or api.iconic(hwnd) or api.foreground() != hwnd:
                    if not paused:
                        samples.setdefault("focusLostNs", []).append(perf_counter_ns())
                        paused = True
                    stop.wait(.005)
                    continue
                paused = False
                require(api.geometry(hwnd) == (window._origin, window.size), "window geometry changed")
                begin = perf_counter_ns()
                require(api.blit(memory, 0, 0, width, height, source, 0, 0, 0x00CC0020) and api.sync(),
                        "client copy")
                end = perf_counter_ns()
                if not api.owned(hwnd, pid) or not api.visible(hwnd) or api.foreground() != hwnd:
                    continue
                samples["frames"].append([begin, end, sha256(pixels).hexdigest()])
                stop.wait(.001)
    except Exception as exc:
        samples["error"] = str(exc)


def summarize_observations(samples, start_ns, close_ns, pauses=()):
    times, changes = [], []
    previous = None
    for begin, end, pin in samples["frames"]:
        require(start_ns <= begin <= end and (not times or times[-1] < begin), "clock mismatch")
        require(len(pin) == 64 and all(ch in "0123456789abcdef" for ch in pin), "client hash")
        if end >= close_ns:
            break
        times.append(end)
        if pin != previous:
            changes.append(end)
            previous = pin
    extra = dict(foregroundSampling=foreground(times, pauses),
                 foregroundChangeObservation=foreground(changes, pauses)) if pauses else {}
    return dict(samples=len(times), changed=len(changes), sampling=distribution(intervals(times)),
                changeObservation=distribution(intervals(changes)), interrupted=interrupted(samples, pauses, close_ns),
                error=samples.get("error"), **extra)


def summarize_compositor(samples, start_ns, close_ns, pauses=()):
    """Report compositor QPC and arrival intervals separately. Preserve gaps."""
    stamps, receipts = [], []
    start = samples.get("startNs")
    if start is not None:
        require(start_ns <= start < close_ns, "compositor setup time")
    skipped = tail = 0
    for stamp, receipt in samples["frames"]:
        require(start is not None and start <= receipt and 0 < stamp <= receipt and stamp % 100 == 0,
                "invalid compositor QPC")
        if stamp < start:
            require(not stamps, "stale frame during capture")
            skipped += 1
        elif receipt >= close_ns:
            tail += 1
        else:
            require(not tail, "frame after close")
            stamps.append(stamp)
            receipts.append(receipt)
    extra = dict(foregroundComposition=foreground(stamps, pauses),
                 foregroundArrival=foreground(receipts, pauses)) if pauses else {}
    return dict(samples=len(stamps), stale=skipped, tail=tail,
                firstNs=stamps[0] if stamps else None, lastNs=stamps[-1] if stamps else None,
                composition=distribution(intervals(stamps)), arrival=distribution(intervals(receipts)),
                interrupted=interrupted(samples, pauses, close_ns), error=samples.get("error"), **extra)


def command(exe, pid, session, out):
    return [str(exe), "--process_id", str(pid), "--session_name", session, "--no_track_input",
            "--no_track_gpu", "--no_console_stats", "--v1_metrics", "--qpc_time",
            "--terminate_on_proc_exit", "--output_file", str(out / "present.csv")]


def report(out, capture, *, profile="pack"):
    raw = Path(capture).read_bytes()
    trace = json.loads(raw)
    pins = {"capture.json": digest(raw)}
    def read(name):
        data = (out / name).read_bytes()
        pins[name] = digest(data)
        return data

    meta = json.loads(read("observer.json"))
    verify_profile(trace, profile, meta)
    require(trace["ok"] and trace["exitCode"] == 0 and trace["closeRequested"] and
            trace["pid"] == trace["health"]["pid"] and
            trace["health"]["application"] in ("starfall", "starport"), "invalid player capture")
    for key in ("pid", "hwnd", "exePin", "healthPin", "canvas", "size", "divisor"):
        require(meta[key] == trace[key], f"unrelated {key}")
    require(meta["presentMon"] == PRESENTMON and meta["frequency"] > 0 and
            trace["ready"] <= meta["startNs"] / 1e9 < trace["closeTime"] <= trace["end"] and
            all(v == s * trace["divisor"] for s, v in zip(trace["size"], trace["canvas"], strict=True)),
            "observer identity or timing mismatch")
    pm, observations, problem = None, None, None
    errors = read("stderr.log")
    encoding = "utf-16" if errors.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
    err = errors.decode(encoding, "replace").strip()
    read("stdout.log")
    if meta["exitCode"] != 0 or err:
        problem = "inspect PresentMon exit code and stderr.log"
    elif not (out / "present.csv").is_file():
        problem = "no PresentMon CSV"
    else:
        try:
            pm = read_csv(read("present.csv"), trace, meta["frequency"], meta["startNs"])
        except (ValueError, csv.Error) as exc:
            problem = str(exc)
    pauses = suspensions(trace)
    extra = dict(suspensionsNs=pauses) if pauses else {}
    if profile == "preview":
        extra.update(profile=profile, playerSchema=trace["schema"])
    if meta.get("compositor"):
        extra["compositor"] = summarize_compositor(json.loads(read("compositor.json")), meta["startNs"],
                                                   round(trace["closeTime"] * 1e9), pauses)
    if meta.get("clientFallback") or (trace["divisor"] != 1 and not meta.get("compositor")):
        observations = summarize_observations(json.loads(read("client.json")), meta["startNs"],
                                             round(trace["closeTime"] * 1e9), pauses)
    return dict(schema="nova.player.display.v1", game=trace["health"]["application"],
                version=trace["health"]["version"], pid=trace["pid"], hwnd=trace["hwnd"], size=trace["size"],
                divisor=trace["divisor"], files=pins, presentMon=pm, presentMonError=problem,
                clientObservations=observations, physicalDisplay=None, **extra)


class Compositor:
    """Isolate blocking WinRT activation. Only the verified player is sent through a private pipe."""
    def __init__(self, window, out):
        self.samples = {"frames": []}
        self.ready = Event()
        source = Path(__file__).resolve().with_name("compositor_clock.py")
        self.process = subprocess.Popen([sys.executable, "-I", "-B", "-S", "-X", "utf8", str(source)],
                                        cwd=out, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                        stderr=subprocess.DEVNULL, creationflags=subprocess.CREATE_NO_WINDOW)
        self.reader = Thread(target=self.collect, daemon=True)
        try:
            self.reader.start()
            window._visible()
            request = dict(hwnd=window.hwnd, pid=window.pid, size=window.size, exe=str(window.exe))
            self.process.stdin.write(json.dumps(request).encode("ascii") + b"\n")
            self.process.stdin.flush()
            if not self.ready.wait(25):
                self.samples["error"] = "capture startup timeout"
        except BaseException:
            self.close()
            raise
        if not self.samples["frames"] or self.samples.get("error"):
            self.close()
            self.samples.setdefault("error", "no compositor frames")

    def collect(self):
        try:
            for line in self.process.stdout:
                name, value = json.loads(line)
                if name == "frame":
                    self.samples["frames"].append(value)
                    self.ready.set()
                elif name == "focusLostNs":
                    self.samples.setdefault(name, []).append(value)
                elif name in ("phase", "startNs", "interruptNs", "error"):
                    self.samples[name] = value
                else:
                    raise ValueError("bad compositor record")
        except Exception as exc:
            self.samples["error"] = str(exc)
        finally:
            self.ready.set()

    def close(self):
        if self.process.stdin.closed:
            return
        self.process.stdin.close()
        try:
            self.process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.samples.setdefault("error", "capture shutdown timeout")
            self.process.kill()  # Only our own noninteractive helper.
            self.process.wait(timeout=5)
        if self.reader.ident is not None:
            self.reader.join(1)
        self.process.stdout.close()
        self.samples["exitCode"] = self.process.returncode
        if self.process.returncode or self.samples.get("phase") != "Closed":
            self.samples.setdefault("error", "abnormal helper exit")
        if self.samples.get("error"):
            self.samples["error"] += " at " + self.samples.get("phase", "startup")


class DisplayTiming:
    """Create after Window.__enter__ and finish after the same Window.__exit__."""
    def __init__(self, window, out, exe, *, compositor=False, profile="pack"):
        verify_profile(window.trace, profile)
        self.profile = profile
        self.window = window
        self.out = Path(out).resolve()
        self.exe = Path(exe).resolve(strict=True)
        require(digest(self.exe.read_bytes()) == PRESENTMON, "expected Intel PresentMon 2.6.1 x64")
        window._visible()
        require(window.pid == window.trace["health"]["pid"], "wrong player")
        require(not self.out.is_relative_to(window.work) and not self.out.is_relative_to(window.app)
                and not any((p / ".git").exists() for p in self.out.parents), "use new external evidence")
        self.out.mkdir(parents=True, exist_ok=False)
        frequency = c.c_longlong()
        require(c.WinDLL("kernel32").QueryPerformanceFrequency(c.byref(frequency)), "no QPC")
        self.name = "Nova-PM-" + uuid4().hex
        self.meta = {k: window.trace[k] for k in ("pid", "hwnd", "exePin", "healthPin", "canvas", "size", "divisor")}
        if profile == "preview":
            self.meta["profile"] = profile
        args = command(self.exe, window.pid, self.name, self.out)
        self.meta.update(frequency=frequency.value, presentMon=PRESENTMON, command=args, startNs=perf_counter_ns())
        self.stop = Event()
        self.thread = None
        self.helper = None
        if compositor:
            self.meta["compositor"] = True
            self.helper = Compositor(window, self.out)
            if self.helper.samples.get("error"):
                self.meta["clientFallback"] = True
        try:
            window._visible()
            with (self.out / "stdout.log").open("xb") as stdout, (self.out / "stderr.log").open("xb") as stderr:
                self.pm = subprocess.Popen(args, cwd=self.out, stdin=subprocess.DEVNULL, stdout=stdout,
                                           stderr=stderr, creationflags=subprocess.CREATE_NO_WINDOW)
        except BaseException:
            if self.helper:
                self.helper.close()
                save(self.out / "compositor.json", self.helper.samples)
            raise
        if self.meta.get("clientFallback") or (not compositor and window.divisor != 1):
            self.samples = {"frames": []}
            self.thread = Thread(target=observe_scaled, args=(window, self.stop, self.samples), daemon=True)
            self.thread.start()

    def stop_sampling(self):
        """Signal WGC before closing its target HWND. Leave PresentMon running."""
        self.stop.set()
        if self.helper:
            self.helper.close()
        if self.thread:
            self.thread.join(1)

    def finish(self):
        self.stop.set()
        # Always stop our ETW session, even when closing the capture target
        # stalls the sampler or a failure prevents a report from being written.
        try:
            self.pm.wait(timeout=5)
        except subprocess.TimeoutExpired:
            # Stop only our unique ETW session. Never disrupt another capture.
            subprocess.run([str(self.exe), "--session_name", self.name, "--terminate_existing_session"],
                           cwd=self.out, capture_output=True, timeout=10, creationflags=subprocess.CREATE_NO_WINDOW)
            self.pm.wait(timeout=5)
        self.meta["exitCode"] = self.pm.returncode
        save(self.out / "observer.json", self.meta)
        if self.helper:
            self.helper.close()
            save(self.out / "compositor.json", self.helper.samples)
        if self.thread:
            self.thread.join(4)
            name = "client.json"
            if self.thread.is_alive():
                frame = sys._current_frames().get(self.thread.ident)
                diagnostic = traceback.format_stack(frame) if frame else []
                save(self.out / name, dict(self.samples, frames=list(self.samples["frames"]),
                                           error="client observer stalled", stack=diagnostic))
                raise ValueError("client observer stalled")
            save(self.out / name, self.samples)
        value = report(self.out, self.window.work / "capture.json", profile=self.profile)
        save(self.out / "report.json", value)
        return {**value, "pin": digest((self.out / "report.json").read_bytes())}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--capture", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--profile", choices=PLAYER_SCHEMA, default="pack")
    options = parser.parse_args()
    stored = (options.out / "report.json").read_bytes()
    require(digest(stored) == options.pin, "wrong display report")
    computed = report(options.out, options.capture, profile=options.profile)
    require(computed == json.loads(stored), "changed evidence")
    print(json.dumps(computed, indent=2))
