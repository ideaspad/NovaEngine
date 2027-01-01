"""Low-rate, read-only Windows child counters and board telemetry for soak runs."""
from contextlib import contextmanager
import csv
import ctypes as c
from ctypes import wintypes as w
from datetime import datetime, timedelta, timezone
import hashlib
import json
import math
import os
from pathlib import Path
import subprocess
import sys
from threading import Event, Thread
from time import perf_counter_ns


FIELDS = {
    "index": "index", "name": "name", "driver_version": "driver", "pci.bus_id": "bus",
    "temperature.gpu": "temperatureC", "power.draw": "powerW",
    "clocks.current.graphics": "graphicsMHz", "clocks.current.memory": "memoryMHz",
    "clocks_event_reasons.active": "reasonMask",
    "clocks_event_reasons.sw_thermal_slowdown": "swThermal",
    "clocks_event_reasons.hw_thermal_slowdown": "hwThermal",
    "clocks_event_reasons.sw_power_cap": "powerCap",
    "clocks_event_reasons_counters.hw_thermal_slowdown": "hwThermalUs",
    "clocks_event_reasons_counters.sw_thermal_slowdown": "swThermalUs",
    "clocks_event_reasons_counters.sw_power_cap": "powerCapUs",
    "utilization.gpu": "utilizationPercent", "fan.speed": "fanPercent", "pstate": "pstate",
    "clocks_event_reasons.gpu_idle": "idle",
}
SECOND = 1_000_000_000
GPU_PERIOD = 5 * SECOND


def require(ok, why):
    if not ok:
        raise ValueError(why)


def pin(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def save(path, value):
    with path.open("x", encoding="utf8") as f:
        json.dump(value, f, allow_nan=False, indent=2)


def read(path):
    return json.loads(path.read_bytes())


def checked(ok):
    if not ok:
        raise c.WinError(c.get_last_error())
    return ok


def utc(ticks):
    return (datetime(1601, 1, 1, tzinfo=timezone.utc) + timedelta(microseconds=ticks // 10)).isoformat()


class Memory(c.Structure):
    _fields_ = [("cb", w.DWORD), ("faults", w.DWORD), ("peak", c.c_size_t),
                ("working", c.c_size_t), ("quota", c.c_size_t * 4),
                ("commit", c.c_size_t), ("peak_charge", c.c_size_t), ("private", c.c_size_t)]


class Process:
    def __init__(self, child):
        require(sys.platform == "win32" and c.sizeof(c.c_void_p) == 8 and
                isinstance(child, subprocess.Popen), "requires a Windows x64 player child")
        self.k = c.WinDLL("kernel32", use_last_error=True)
        self.u = c.WinDLL("user32", use_last_error=True)
        self.next_thread = getattr(c.WinDLL("ntdll"), "NtGetNextThread", None)
        self.h = w.HANDLE(int(child._handle))  # Owned by the caller's Popen, never reopen a PID.
        self.pid = child.pid
        require(self.k.GetProcessId(self.h) == child.pid, "different child")

    def check_exe(self, exe):
        buf = c.create_unicode_buffer(32768)
        length = w.DWORD(len(buf))
        checked(self.k.QueryFullProcessImageNameW(self.h, 0, buf, c.byref(length)))
        require(Path(buf.value).samefile(exe), "different executable")

    def threads(self):
        # Restrict enumeration to the child handle. Never snapshot the system thread table.
        if self.next_thread is None:
            return None
        previous = None
        try:
            for count in range(4096):
                current = w.HANDLE()
                status = self.next_thread(self.h, previous, 0x800, 0, 0, c.byref(current)) & 0xFFFFFFFF
                if status == 0x8000001A:  # STATUS_NO_MORE_ENTRIES
                    return count
                if status:
                    return None
                if previous:
                    checked(self.k.CloseHandle(previous))
                previous = current
        finally:
            if previous:
                checked(self.k.CloseHandle(previous))
        return None

    def gui(self, flag):
        c.set_last_error(0)
        count = self.u.GetGuiResources(self.h, flag)
        return None if not count and c.get_last_error() else count

    def counters(self):
        times = [w.FILETIME() for _ in range(4)]
        checked(self.k.GetProcessTimes(self.h, *(c.byref(t) for t in times)))
        created, exited, kernel, user = (t.dwHighDateTime << 32 | t.dwLowDateTime for t in times)
        m = Memory(cb=c.sizeof(Memory))
        checked(self.k.K32GetProcessMemoryInfo(self.h, c.byref(m), m.cb))
        return dict(created=created, exited=exited, kernel100ns=kernel, user100ns=user,
                    workingSetBytes=m.working, privateBytes=m.private,
                    peakWorkingSetBytes=m.peak, peakCommitBytes=m.peak_charge)

    def sample(self):
        start = perf_counter_ns()
        row = self.counters()
        count = w.DWORD()
        checked(self.k.GetProcessHandleCount(self.h, c.byref(count)))
        row.update(handles=count.value, threads=self.threads(), gdi=self.gui(0), user=self.gui(1))
        require(self.k.WaitForSingleObject(self.h, 0) == 258, "child exited during sampling")
        return dict(startNs=start, endNs=perf_counter_ns(), process=row)


def query_gpu():
    exe = Path(os.environ["SystemRoot"]) / "System32/nvidia-smi.exe"
    command = [str(exe), "--id=0", "--query-gpu=" + ",".join(FIELDS), "--format=csv,noheader,nounits"]
    start = perf_counter_ns()
    try:
        # run() reaps its own tool on timeout. No shell, no process or application inventory.
        r = subprocess.run(command, stdin=subprocess.DEVNULL, capture_output=True, timeout=1.5,
                           creationflags=subprocess.CREATE_NO_WINDOW)
        value = dict(status=r.returncode, csv=r.stdout.decode("utf8", "replace").strip())
    except (OSError, subprocess.TimeoutExpired) as exc:
        value = dict(status=type(exc).__name__, csv="")
    return dict(startNs=start, endNs=perf_counter_ns(), gpu=value)


def parse_gpu(row):
    if row["status"] != 0:
        return {}
    rows = list(csv.reader(row["csv"].splitlines(), skipinitialspace=True))
    require(len(rows) == 1 and len(rows[0]) == len(FIELDS), "invalid GPU response")
    values = {}
    for key, raw in zip(FIELDS.values(), rows[0]):
        if raw in ("", "N/A", "[N/A]", "[Not Supported]", "[Not Available]"):
            value = None
        elif key in ("name", "driver", "bus", "reasonMask", "pstate"):
            value = raw
        elif key in ("idle", "hwThermal", "swThermal", "powerCap"):
            require(raw in ("Active", "Not Active"), "invalid clock event")
            value = raw == "Active"
        else:
            value = float(raw) if key == "powerW" else int(raw)
            require(math.isfinite(value) and value >= 0, "invalid GPU value")
        values[key] = value
    require(values["index"] == 0, "unexpected GPU index")
    return values


def stats(rows, key):
    series = [r.get(key) for r in rows]
    valid = [v for v in series if v is not None]
    return dict(first=series[0], last=series[-1], min=min(valid, default=None), max=max(valid, default=None),
                delta=series[-1] - series[0] if None not in (series[0], series[-1]) else None,
                missing=len(rows) - len(valid))


def summarize(folder):
    info = read(folder / "interval.json")
    require(info["schema"] == "nova.soak.resources.v1" and info["clock"] == "perf_counter_ns"
            and info["gpuFields"] == list(FIELDS), "different resource schema")
    path = folder / "samples.jsonl"
    rows = [json.loads(line) for line in path.read_bytes().splitlines()]
    start, end = info["beginNs"], info["endNs"]
    require(0 < start < end, "empty workload")
    previous = 0
    for r in rows:
        require(previous <= r["startNs"] <= r["endNs"] and (("process" in r) != ("gpu" in r)),
                "unordered readings")
        previous = r["endNs"]
    counts = {}
    for kind in ("process", "gpu"):
        series = [r for r in rows if kind in r]
        require(len(series) >= 2 and series[0]["endNs"] <= start < end <= series[-1]["startNs"],
                "incomplete sample boundaries")
        counts[kind] = dict(samples=len(series), maxReadNs=max(r["endNs"] - r["startNs"] for r in series),
                            maxGapNs=max(b["startNs"] - a["startNs"] for a, b in zip(series, series[1:])))
    proc = [r["process"] for r in rows if "process" in r]
    for p in proc:
        require(utc(p["created"]) == info["startUtc"] and p["exited"] == 0
                and all(v is None or type(v) is int and v >= 0 for v in p.values())
                and p["peakCommitBytes"] >= p["privateBytes"]
                and p["peakWorkingSetBytes"] >= p["workingSetBytes"], "bad child sample")
    require(all(p["created"] == proc[0]["created"] for p in proc), "different process birth")
    for key in ("kernel100ns", "user100ns", "peakWorkingSetBytes", "peakCommitBytes"):
        require(all(a[key] <= b[key] for a, b in zip(proc, proc[1:])), "regressed " + key)
    counters = counts["process"]
    counters.update({k: stats(proc, k) for k in ("workingSetBytes", "privateBytes", "handles", "threads", "gdi", "user")})
    for key in ("peakWorkingSetBytes", "peakCommitBytes"):
        counters[key] = proc[-1][key]
    counters["cpuNs"] = sum(proc[-1][k] - proc[0][k] for k in ("kernel100ns", "user100ns")) * 100
    readings = [parse_gpu(r["gpu"]) for r in rows if "gpu" in r]
    ids = {(r["bus"], r["driver"], r["name"]) for r in readings if r}
    require(len(ids) <= 1, "GPU changed")
    bus, driver, name = next(iter(ids), (None, None, None))
    gpu = counts["gpu"]
    gpu.update(bus=bus, driver=driver, name=name, failedQueries=readings.count({}))
    for k in ("temperatureC", "powerW", "graphicsMHz", "memoryMHz", "utilizationPercent", "fanPercent",
              "hwThermalUs", "swThermalUs", "powerCapUs"):
        gpu[k] = stats(readings, k)
        if k.endswith("Us"):
            values = [r[k] for r in readings if r.get(k) is not None]
            if any(a > b for a, b in zip(values, values[1:])):
                gpu[k].update(delta=None, counterReset=True)
    for k in ("hwThermal", "swThermal", "powerCap", "idle"):
        gpu[k] = dict(active=sum(r.get(k) is True for r in readings),
                      missing=sum(r.get(k) is None for r in readings))
    return dict(**info, samplesPin=pin(path), intervalPin=pin(folder / "interval.json"), **counts)


def verify(folder, expected_pin):
    folder = Path(folder)
    path = folder / "report.json"
    require(pin(path) == expected_pin, "changed resource report")
    result = summarize(folder)
    require(read(path) == result, "changed samples")
    return result


@contextmanager
def monitor(child, exe, folder):
    """Begin after player readiness, finish while the same player is still alive."""
    folder, exe = Path(folder).resolve(), Path(exe).resolve(strict=True)
    require(not folder.is_relative_to(exe.parent) and not any((d / ".git").exists() for d in folder.parents),
            "choose a separate new output directory")
    process = Process(child)
    process.check_exe(exe)
    require(child.poll() is None, "requires a live child")
    folder.mkdir(parents=True)
    window = dict(schema="nova.soak.resources.v1", pid=child.pid, exePin=pin(exe), exe=str(exe),
                  clock="perf_counter_ns", processPeriodNs=SECOND, gpuPeriodNs=GPU_PERIOD,
                  gpuFields=list(FIELDS))
    stop = Event()
    errors = []
    with (folder / "samples.jsonl").open("x", encoding="utf8", buffering=1) as stream:
        def append(row):
            stream.write(json.dumps(row, allow_nan=False) + "\n")

        def collect():
            due_process = window["beginNs"] + SECOND
            due_gpu = window["beginNs"] + GPU_PERIOD
            try:
                while not stop.wait(max(0, min(due_process, due_gpu) - perf_counter_ns()) / SECOND):
                    now = perf_counter_ns()
                    if now >= due_process:
                        append(process.sample())
                        due_process += SECOND * (1 + (now - due_process) // SECOND)
                    if now >= due_gpu:
                        append(query_gpu())
                        due_gpu += GPU_PERIOD * (1 + (now - due_gpu) // GPU_PERIOD)
            except Exception as exc:
                errors.append(exc)

        append(query_gpu())
        first = process.sample()
        append(first)
        window.update(startUtc=utc(first["process"]["created"]), beginNs=perf_counter_ns())
        worker = Thread(target=collect, name="NovaResourceSampler")
        worker.start()
        try:
            yield window
        finally:
            window["endNs"] = perf_counter_ns()
            stop.set()
            worker.join()
        if errors:
            raise errors[0]
        append(process.sample())
        append(query_gpu())
        require(child.poll() is None, "player terminated during readback")
    save(folder / "interval.json", window)
    window["summary"] = summarize(folder)
    save(folder / "report.json", window["summary"])
    window["pin"] = pin(folder / "report.json")


def after_exit(child, folder, report_pin):
    folder = Path(folder)
    info = verify(folder, report_pin)
    require(child.poll() is not None and child.pid == info["pid"], "wait for the original player")
    data = Process(child).counters()
    require(utc(data["created"]) == info["startUtc"] and data["exited"] > data["created"],
            "unexpected lifetime")
    result = dict(reportPin=report_pin, pid=child.pid, exitCode=child.returncode,
                  cpuNs=(data["kernel100ns"] + data["user100ns"]) * 100, **data)
    path = folder / "exit.json"
    save(path, result)
    return dict(pin=pin(path), **result)


def verify_exit(folder, report_pin, exit_pin):
    folder = Path(folder)
    report = verify(folder, report_pin)
    path = folder / "exit.json"
    require(pin(path) == exit_pin, "changed exit counters")
    end = read(path)
    require(end["reportPin"] == report_pin and end["pid"] == report["pid"]
            and utc(end["created"]) == report["startUtc"] and end["exited"] > end["created"]
            and end["cpuNs"] == 100 * (end["kernel100ns"] + end["user100ns"]),
            "wrong exit counters")
    records = (json.loads(row) for row in (folder / "samples.jsonl").read_bytes().splitlines())
    last = [r["process"] for r in records if "process" in r][-1]
    require(end["created"] == last["created"] and all(end[k] >= last[k] for k in
            ("kernel100ns", "user100ns", "peakWorkingSetBytes", "peakCommitBytes")), "invalid final counters")
    return dict(pin=exit_pin, **end)
