"""Out-of-process Windows observations for RFFX-03.

QPC brackets include observer cost. CPU and GPU utilization are machine totals,
not costs attributed to the game. Never poll inside the plain control runs.
"""
from __future__ import annotations

import csv
import ctypes as c
import datetime as dt
import json
import os
from pathlib import Path
import platform
import shutil
import subprocess
import time

FIELDS = ("pci.device_id", "name", "driver_version", "temperature.gpu", "utilization.gpu",
          "clocks.current.graphics", "clocks.current.memory", "pstate", "power.draw")
PERIOD_SECONDS = 10


def utc():
    return dt.datetime.now(dt.timezone.utc).isoformat()


def counter(function):
    value = c.c_longlong()
    if not function(c.byref(value)):
        raise c.WinError()
    return value.value


def qpc():
    return counter(c.windll.kernel32.QueryPerformanceCounter)


def machine(out):
    kernel = c.windll.kernel32
    # GetDeviceCaps on the desktop is only the default display's nominal Hz.
    user, gdi = c.windll.user32, c.windll.gdi32
    user.GetDC.restype = c.c_void_p
    monitor = c.c_void_p(user.GetDC(None))
    refresh = gdi.GetDeviceCaps(monitor, 116) if monitor else None
    if monitor:
        user.ReleaseDC(None, monitor)
    return dict(utc=utc(), frequency=counter(kernel.QueryPerformanceFrequency), system=platform.platform(),
                arch=platform.machine(), python=platform.python_version(), cpu=platform.processor(),
                logicalCpus=os.cpu_count(), freeBytes=shutil.disk_usage(out).free,
                desktopHz=refresh if refresh and refresh > 1 else None, nvidiaSmi=shutil.which("nvidia-smi"),
                samplePeriodSeconds=PERIOD_SECONDS, displayTime="Unavailable", cpuTemperature="Unavailable",
                contention="system totals only, competing processes not attributed")


def gpu(executable):
    if not executable:
        return dict(unavailable="nvidia-smi not installed")
    failures = []
    for extra in (("clocks_throttle_reasons.active",), ()):
        fields = FIELDS + extra
        command = [executable, "--query-gpu=" + ",".join(fields), "--format=csv,noheader,nounits"]
        try:
            result = subprocess.run(command, capture_output=True, timeout=3, creationflags=subprocess.CREATE_NO_WINDOW)
            lines = result.stdout.decode("utf-8", "replace").strip().splitlines()
            if not result.returncode and lines:
                values = [dict(zip(fields, line, strict=True)) for line in csv.reader(lines, skipinitialspace=True)]
                return dict(command=command, devices=values, unavailable=failures)
            reason = (result.stderr or result.stdout).decode("utf-8", "replace").strip()
        except (OSError, ValueError, subprocess.TimeoutExpired) as error:
            reason = str(error)
        failures.append(dict(command=command, reason=reason))
    return dict(unavailable=failures)


class ProcessMemory(c.Structure):
    # PROCESS_MEMORY_COUNTERS_EX uses pointer-sized sizes on Windows x64.
    _fields_ = [("cb", c.c_uint32), ("faults", c.c_uint32),
                ("peak", c.c_size_t), ("working", c.c_size_t),
                ("quota", c.c_size_t * 4), ("pagefile", c.c_size_t),
                ("peakPagefile", c.c_size_t), ("private", c.c_size_t)]


def process_snapshot(pid):
    result = dict(pid=pid, begin=qpc(), workingSet=None, peakWorkingSet=None, privateBytes=None,
                  handles=None, errors={})
    kernel = c.WinDLL("kernel32", use_last_error=True)
    kernel.OpenProcess.restype = c.c_void_p
    handle = c.c_void_p(kernel.OpenProcess(0x0400, False, pid))  # PROCESS_QUERY_INFORMATION
    if not handle:
        result["errors"]["OpenProcess"] = c.get_last_error()
    else:
        try:
            memory = ProcessMemory(cb=c.sizeof(ProcessMemory))
            if kernel.K32GetProcessMemoryInfo(handle, c.byref(memory), memory.cb):
                result.update(workingSet=memory.working, peakWorkingSet=memory.peak, privateBytes=memory.private)
            else:
                result["errors"]["GetProcessMemoryInfo"] = c.get_last_error()
            handles = c.c_uint32()
            if kernel.GetProcessHandleCount(handle, c.byref(handles)):
                result["handles"] = handles.value
            else:
                result["errors"]["GetProcessHandleCount"] = c.get_last_error()
        finally:
            if not kernel.CloseHandle(handle):
                result["errors"]["CloseHandle"] = c.get_last_error()
    result["end"] = qpc()
    return result


def probe(label, executable, pid=None):
    start = qpc()
    process = process_snapshot(pid) if pid else None
    kernel = c.windll.kernel32
    idle, system, user = (c.c_ulonglong() for _ in range(3))
    cpu = None
    if kernel.GetSystemTimes(c.byref(idle), c.byref(system), c.byref(user)):
        # Kernel time includes idle. FILETIME counters are in 100 ns.
        cpu = dict(total=system.value + user.value, idle=idle.value)
    memory = (c.c_ulonglong * 8)(64)  # MEMORYSTATUSEX starts with dwLength and dwMemoryLoad
    available = memory[2] if kernel.GlobalMemoryStatusEx(c.byref(memory)) else None
    power = (c.c_ubyte * 12)()  # ACLineStatus, 255 means unavailable
    ac = power[0] if kernel.GetSystemPowerStatus(c.byref(power)) and power[0] != 255 else None
    return dict(point=label, utc=utc(), start=start, cpu100ns=cpu, availableBytes=available,
                acOnline=ac, process=process, gpu=gpu(executable), end=qpc())


def execute(folder: Path, command, cwd: Path, env, item, machine_info):
    """Archive raw observations even on a timeout, game failure or interruption."""
    folder.mkdir(parents=True)
    watch = item.get("kind") in ("pair", "steady")
    duration = item.get("seconds", 0) + item.get("warmup", 0)
    receipt = dict(command=command, cwd=str(cwd), utc=utc(), watch=watch, exit=None)
    with (folder / "system.jsonl").open("x", encoding="utf-8") as samples:
        def observe(point, pid=None):
            print(json.dumps(probe(point, machine_info["nvidiaSmi"], pid)), file=samples, flush=True)

        if duration:
            observe("before")
        try:
            receipt["begin"] = qpc()
            with (folder / "stdout.log").open("xb") as stdout, (folder / "stderr.log").open("xb") as stderr:
                with subprocess.Popen(command, cwd=cwd, env=env, stdout=stdout, stderr=stderr,
                                      creationflags=subprocess.CREATE_NO_WINDOW) as process:
                    receipt["pid"] = process.pid
                    # Include the start of warmup, then poll on a fixed cadence.
                    next_poll = time.monotonic()
                    deadline = next_poll + duration + 180
                    try:
                        while process.poll() is None:
                            now = time.monotonic()
                            left = deadline - now
                            if left <= 0:
                                raise subprocess.TimeoutExpired(command, duration + 180)
                            if watch and now >= next_poll:
                                observe("during", process.pid)
                                next_poll += PERIOD_SECONDS
                                continue
                            try:
                                process.wait(timeout=min(next_poll - now, left) if watch else left)
                            except subprocess.TimeoutExpired:
                                continue
                    finally:
                        if process.poll() is None:
                            process.kill()
                        receipt["exit"] = process.wait()
        finally:
            receipt["end"] = qpc()
            with (folder / "command.json").open("x", encoding="utf-8") as stream:
                json.dump(receipt, stream, indent=2)
            if duration:
                observe("after")
        if receipt["exit"] != 0:
            raise RuntimeError(f"{item['name']} failed; see {folder / 'stderr.log'}")
