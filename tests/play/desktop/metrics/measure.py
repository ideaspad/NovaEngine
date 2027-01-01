"""Attach Windows lifetime counters to a fresh, verified A01/B02 receipt run."""
import argparse
import ctypes as c
from ctypes import wintypes as w
from datetime import datetime, timedelta, timezone
import json
from pathlib import Path
import sys
from time import perf_counter_ns
from unittest.mock import patch

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "receipt"))
import receipt
from receipt import digest, read, require, save


class Memory(c.Structure):
    # PROCESS_MEMORY_COUNTERS_EX
    _fields_ = [("cb", w.DWORD), ("faults", w.DWORD), ("peak", c.c_size_t),
                ("working", c.c_size_t), ("quota", c.c_size_t * 4),
                ("charge", c.c_size_t), ("peak_charge", c.c_size_t), ("private", c.c_size_t)]


def check(value):
    if not value:
        raise c.WinError(c.get_last_error())
    return value


def utc(ticks):
    return datetime(1601, 1, 1, tzinfo=timezone.utc) + timedelta(microseconds=ticks // 10)


class Counters:
    """Hold one read-only handle from window readiness to process termination."""
    def __init__(self, pid, exe, birth):
        require(sys.platform == "win32" and c.sizeof(c.c_void_p) == 8, "requires Windows x64")
        self.api = k = c.WinDLL("kernel32", use_last_error=True)
        k.OpenProcess.restype = w.HANDLE
        self.handle = w.HANDLE(check(k.OpenProcess(0x101000, False, pid)))  # query limited + synchronize
        try:
            buf = c.create_unicode_buffer(32768)
            length = w.DWORD(len(buf))
            check(k.QueryFullProcessImageNameW(self.handle, 0, buf, c.byref(length)))
            require(Path(buf.value).samefile(exe) and k.WaitForSingleObject(self.handle, 0) == 258,
                    "wrong executable or exited")
            self.start = self.snapshot()
            require(utc(self.start["created"]) == birth and self.start["exited"] == 0, "wrong process")
        except BaseException:
            self.close()
            raise

    def snapshot(self):
        times = [w.FILETIME() for _ in range(4)]
        check(self.api.GetProcessTimes(self.handle, *(c.byref(t) for t in times)))
        memory = Memory(cb=c.sizeof(Memory))
        check(self.api.K32GetProcessMemoryInfo(self.handle, c.byref(memory), memory.cb))
        created, exited, kernel, user = (t.dwHighDateTime << 32 | t.dwLowDateTime for t in times)
        return dict(clockNs=perf_counter_ns(), created=created, exited=exited,
                    kernel100ns=kernel, user100ns=user, peakWorkingSetBytes=memory.peak,
                    peakCommitBytes=memory.peak_charge, workingSetBytes=memory.working,
                    privateBytes=memory.private)

    def after_exit(self):
        require(self.api.WaitForSingleObject(self.handle, 2000) == 0, "process has not terminated")
        code = w.DWORD()
        check(self.api.GetExitCodeProcess(self.handle, c.byref(code)))
        require(code.value == 0, "player failed to exit cleanly")
        return self.snapshot()

    def close(self):
        check(self.api.CloseHandle(self.handle))


def observed(base, folder):
    class MeasuredPlayer(base):
        meter = None

        def open(self):
            super().open()
            self.meter = Counters(self.pid, self.session.exe, self.start)

        def close(self):
            try:
                try:
                    if self.meter:
                        last = self.meter.snapshot()
                finally:
                    super().close()
                if self.meter:
                    save(folder / f"{self.session.game}-{self.phase}.json",
                         dict(game=self.session.game, phase=self.phase, pid=self.pid, health=digest(self.health),
                              ready=self.meter.start, beforeClose=last, terminated=self.meter.after_exit()))
            finally:
                if self.meter:
                    self.meter.close()

    return MeasuredPlayer


def summarize(raw, game, step, health):
    require(raw["game"] == game and raw["phase"] == step["phase"]
            and raw["pid"] == step["pid"] == health["pid"]
            and raw["health"] == step["health"], "unrelated counter file")
    a, b, end = (raw[k] for k in ("ready", "beforeClose", "terminated"))
    for point in (a, b, end):
        require(all(type(v) is int and v >= 0 for v in point.values())
                and point["peakWorkingSetBytes"] >= point["workingSetBytes"]
                and point["peakCommitBytes"] >= point["privateBytes"], "invalid process counters")
    require(a["created"] == b["created"] == end["created"] and
            utc(a["created"]) == datetime.fromisoformat(health["startUtc"])
            and a["exited"] == b["exited"] == 0 and end["exited"] > end["created"]
            and a["clockNs"] < b["clockNs"] < end["clockNs"], "wrong counter interval")
    for key in ("kernel100ns", "user100ns", "peakWorkingSetBytes", "peakCommitBytes"):
        require(a[key] <= b[key] <= end[key], "counter regressed: " + key)
    return dict(game=game, phase=step["phase"], version=step["version"], pid=step["pid"],
                peakWorkingSetBytes=end["peakWorkingSetBytes"], peakCommitBytes=end["peakCommitBytes"],
                kernelNs=end["kernel100ns"] * 100, userNs=end["user100ns"] * 100,
                readyToCloseNs=b["clockNs"] - a["clockNs"],
                readyToCloseCpuNs=sum((b[k] - a[k]) * 100 for k in ("kernel100ns", "user100ns")))


def report(folder, out, pin):
    rows = receipt.load_review(out / "review.json", pin)
    files, results = {}, []
    for item in rows:
        game = item["game"]
        require([s["phase"] for s in item["steps"]] == [0, 1, 2], "requires A B B")
        for step in item["steps"]:
            phase = step["phase"]
            raw = (folder / f"{game}-{phase}.json").read_bytes()
            phase_dir = out / "evidence" / game / f"phase{phase}"
            health = (phase_dir / "health.json").read_bytes()
            require(digest(health) == step["health"], "changed health receipt")
            trace = (phase_dir / "steps.jsonl").read_bytes()
            require(digest(trace) == item["rawFiles"][f"phase{phase}/steps.jsonl"], "changed event log")
            events = [receipt.parse(line) for line in trace.splitlines()]
            stamps = [event["stamp"] for event in events if event["action"] == "capture"]
            record = receipt.parse(raw)
            require(len(stamps) == step["frames"] and stamps
                    and record["ready"]["clockNs"] < min(stamps)
                    and max(stamps) < record["beforeClose"]["clockNs"], "frames outside measured interval")
            files[f"{game}-{phase}.json"] = digest(raw)
            results.append(summarize(record, game, step, receipt.parse(health)))
    return dict(schema="nova.windows.player.counters.v1", reviewPin=pin, files=files, processes=results,
                unmeasured=["managedAllocations", "nativeAllocations", "gcPause", "frameIntervals",
                            "displayIntervals", "gpuMemory", "physicalOffline", "independentHardware"])


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("action", choices=("live", "verify"))
    for arg in ("metrics", "out", "release", "pins", "dotnet"):
        parser.add_argument("--" + arg, type=Path, required=arg in ("metrics", "out"))
    parser.add_argument("--exclusive-desktop", action="store_true")
    parser.add_argument("--report-pin")
    args = parser.parse_args()
    folder = args.metrics
    path = folder / "report.json"
    if args.action == "live":
        require(args.exclusive_desktop and args.release and args.pins and args.dotnet and not args.report_pin,
                "requires --exclusive-desktop, --release, --pins and --dotnet")
        release = receipt.Release(args.release, args.pins)
        require(args.out.resolve().parent == folder.resolve().parent and args.out.resolve() != folder.resolve(),
                "use separate new sibling directories")
        receipt.fresh(folder, release)
        import capture
        command = [str(receipt.__file__), "live", "--exclusive-desktop"]
        for arg in ("out", "release", "pins", "dotnet"):
            command.extend(["--" + arg, str(getattr(args, arg))])
        with patch.object(capture, "Player", observed(capture.Player, folder)), patch.object(sys, "argv", command):
            receipt.main()
        save(path, report(folder, args.out, digest((args.out / "review.json").read_bytes())))
    else:
        require(not (args.exclusive_desktop or args.release or args.pins or args.dotnet)
                and digest(path.read_bytes()) == args.report_pin, "verify requires original --report-pin")
        expected = read(path)
        require(report(folder, args.out, expected["reviewPin"]) == expected, "counter report mismatch")
    print(json.dumps(dict(metricsPin=digest(path.read_bytes()), processes=6)))


if __name__ == "__main__":
    main()
