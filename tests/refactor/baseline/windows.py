"""Drive the unmodified Windows host off screen. No global input or desktop switch."""
import ctypes as c
from ctypes import wintypes as w
import json
import os
from statistics import median
import time


KEYS = {"Right": (0x27, 2), "Z": (ord("Z"), 5)}


def require(condition, detail):
    if not condition:
        raise ValueError(detail)


def parse(text):
    rows = {}
    for line in text.splitlines():
        if line.startswith("WIN_"):
            tag, *words = line.split()
            row = dict(word.split("=", 1) for word in words)
            require(len(words) == len(row), "Ambiguous host log")
            rows.setdefault(tag[4:], []).append(row)
    return rows


def validate(text, code, pid, receipt, keys, missing_game=False):
    """Correlate this process, package, content, ordered input and presented frames."""
    rows = parse(text)
    if missing_game:
        # NOVA_LANG_UNAVAILABLE, Stage::Config, ERROR_FILE_NOT_FOUND.
        require(code == 3 and rows == {"LOAD": [dict(status="10", stage="1", detail="2")]},
                "Missing Game.dll was not rejected at load")
        return {"loader": rows["LOAD"][0]}
    require(code == 0 and not {"LOAD", "ERROR", "UNAVAILABLE"} & rows.keys(), "Runtime error")
    start, = rows["START"]
    stop, = rows["STOP"]
    require(start["pid"] == str(pid) and start["mode"] == "managed" and start["vm"] == "1"
            and start["profile"] == receipt["profile"] and start["backend"] == "d3d12"
            and start["build"] == receipt["buildId"] and start["languageBuild"] == receipt["languageBuildId"],
            "Wrong process, host or SDK")
    require(all(stop[k] == "1" for k in ("ok", "released", "closed", "vm"))
            and all(stop[k] == "0" for k in ("open", "run", "stop", "sourceReferences", "dropped")),
            "Incomplete game run or shutdown")
    require([row["phase"] for row in rows["MEMORY"]] == ["open", "stop"], "Missing memory sample")
    if not keys:
        require(not {"PRESENT", "SAMPLE", "RECEIPT", "INPUT"} & rows.keys()
                and all(stop[k] == "0" for k in ("frames", "samples", "inputs", "receipts"))
                and all(item["focused"] == "0" for item in rows["FOCUS"]),
                "Unexpected activity during background startup")
        return dict(start=start, stop=stop, memory=rows["MEMORY"], presentation="not-tested")
    require(int(stop["frames"]) == int(stop["samples"]) == len(rows.get("SAMPLE", [])) > 0
            and len(rows.get("PRESENT", [])) > 0, "No sampled frames")
    for item in rows["PRESENT"] + rows["RECEIPT"]:
        require(all(start[k] == item[k] for k in ("id", "runtimeGeneration")), "Cross-instance evidence")
    content = receipt["content"]["p"]
    by_frame = {}
    samples = {item["frame"]: item for item in rows["SAMPLE"]}
    require(list(samples) == [str(i) for i in range(1, len(rows["SAMPLE"]) + 1)]
            and all(s["readback"] in ("0", "1") and int(s["tickNs"]) >= 0 for s in samples.values()),
            "Invalid sample sequence")
    for item in rows["PRESENT"]:
        require(item["version"] == "0" and item["build"] == content["buildId"]
                and item["revision"] == content["contentRevision"], "Wrong content")
        require(all(int(item[k]) > 0 for k in ("width", "height", "records", "frame", "present", "submission"))
                and int(item["doneNs"]) >= int(item["nowNs"]) and item["frame"] not in by_frame,
                "No valid presentation")
        sample = samples.get(item["frame"])
        require(sample and sample["readback"] == "1" and all(item[k] == sample[k] for k in
                ("present", "width", "height", "generation", "version", "submission", "mount", "elapsedNs"))
                and sample["startNs"] == item["nowNs"]
                and int(sample["tickNs"]) == int(item["doneNs"]) - int(item["nowNs"]),
                "Frame sample and presentation diverged")
        by_frame[item["frame"]] = item
    require(set(by_frame) == {f for f, s in samples.items() if s["readback"] == "1"},
            "Unpaired readback")
    expected = [(action, str(KEYS[key][1])) for key in keys for action in ("press", "release")]
    require([(i["action"], i["code"]) for i in rows["INPUT"]] == expected
            and int(stop["inputs"]) == int(stop["receipts"]) == len(expected), "Unexpected input sequence")
    previous = int(rows["PRESENT"][0]["frame"])
    for n, (edge, delivery) in enumerate(zip(rows["INPUT"], rows["RECEIPT"], strict=True), 1):
        require(edge["serial"] == delivery["serial"] == str(n) and edge["status"] == "0"
                and delivery["result"] == "game", "Unexpected input delivery")
        frame = delivery["frame"]
        require(frame in by_frame and int(by_frame[frame]["edges"]) > 0
                and int(frame) >= previous + n % 2, "Missing input frame or premature next action")
        previous = int(frame)
    for frame, item in by_frame.items():
        require(sum(edge["frame"] == frame for edge in rows["RECEIPT"]) == int(item["edges"]),
                "Unexpected edge count")
    ticks = sorted(int(sample["tickNs"]) for sample in rows["SAMPLE"])
    return dict(start=start, stop=stop, memory=rows["MEMORY"], firstPresent=rows["PRESENT"][0],
                receiptFrames=[int(row["frame"]) for row in rows["RECEIPT"]],
                tickNs=dict(count=len(ticks), median=median(ticks), maximum=ticks[-1]))


def bind(dll, name, result, *args):
    fn = getattr(dll, name)
    fn.restype, fn.argtypes = result, args
    return fn


def checked(handle):
    if not handle:
        raise c.WinError(c.get_last_error())
    return handle


class Startup(c.Structure):
    _fields_ = ([("cb", w.DWORD), ("reserved", w.LPWSTR), ("desktop", w.LPWSTR), ("title", w.LPWSTR)]
                + [(name, w.DWORD) for name in ("x", "y", "cx", "cy", "columns", "rows", "fill", "flags")]
                + [("show", w.WORD), ("reservedBytes", w.WORD), ("data", c.c_void_p)]
                + [(name, w.HANDLE) for name in ("stdin", "stdout", "stderr")])


class Process(c.Structure):
    _fields_ = [("handle", w.HANDLE), ("thread", w.HANDLE), ("pid", w.DWORD), ("tid", w.DWORD)]


def drive(process, user, wait, log, keys, left):
    callback = c.WINFUNCTYPE(w.BOOL, w.HWND, w.LPARAM)
    windows = bind(user, "EnumDesktopWindows", w.BOOL, w.HANDLE, callback, w.LPARAM)
    pid_of = bind(user, "GetWindowThreadProcessId", w.DWORD, w.HWND, c.POINTER(w.DWORD))
    class_of = bind(user, "GetClassNameW", c.c_int, w.HWND, w.LPWSTR, c.c_int)
    post = bind(user, "PostMessageW", w.BOOL, w.HWND, w.UINT, w.WPARAM, w.LPARAM)
    rect = bind(user, "GetWindowRect", w.BOOL, w.HWND, c.POINTER(w.RECT))
    found = []

    @callback
    def collect(hwnd, _):
        pid = w.DWORD()
        name = c.create_unicode_buffer(128)
        pid_of(hwnd, c.byref(pid))
        if pid.value == process.pid and class_of(hwnd, name, len(name)) and name.value == "NovaLibraryD3D12":
            found.append(hwnd)
        return True

    sent = 0
    activated = False
    limit = time.monotonic() + 20
    while wait(process.handle, 15) == 258:  # WAIT_TIMEOUT
        if time.monotonic() > limit:
            raise TimeoutError(f"No completed input/present sequence. See {log}")
        # The host flushes stdout after each sampled presentation. Wait for a
        # complete line so a mid-write read cannot acknowledge an input early.
        rows = parse(log.read_text(encoding="utf-8").rpartition("\n")[0])
        if not found:
            checked(windows(None, collect, 0))
            if not found:
                continue
            require(len(found) == 1, "Expected exactly one game window")
        area = w.RECT()
        checked(rect(found[0], c.byref(area)))
        require(area.right < left, f"Window on desktop {area.left}, {area.right}")
        if rows.get("FOCUS") and not activated:
            if not keys:
                checked(post(found[0], 0x0010, 0, 0))  # WM_CLOSE after suspended startup
                return
            checked(post(found[0], 0x0006, 1, 0))  # WM_ACTIVATE / WA_ACTIVE, target window only
            activated = True
        if not rows.get("PRESENT"):
            continue
        if sent:
            delivered = rows.get("RECEIPT", [])
            if len(delivered) < 2 * sent or delivered[-1]["frame"] != rows["PRESENT"][-1]["frame"]:
                continue
        if sent == len(keys):
            checked(post(found[0], 0x0010, 0, 0))  # WM_CLOSE
            return
        vk, _ = KEYS[keys[sent]]
        checked(post(found[0], 0x0100, vk, 1))
        checked(post(found[0], 0x0101, vk, 0xC0000001))
        sent += 1


def launch(app, out, label, receipt, keys, missing_game=False):
    """Place CW_USEDEFAULT left of the virtual desktop. SW_HIDE suspends before the first tick."""
    import msvcrt
    user = c.WinDLL("user32", use_last_error=True)
    kernel = c.WinDLL("kernel32", use_last_error=True)
    metrics = bind(user, "GetSystemMetrics", c.c_int, c.c_int)
    create = bind(kernel, "CreateProcessW", w.BOOL, w.LPCWSTR, w.LPWSTR, c.c_void_p, c.c_void_p,
                  w.BOOL, w.DWORD, c.c_void_p, w.LPCWSTR, c.POINTER(Startup), c.POINTER(Process))
    close = bind(kernel, "CloseHandle", w.BOOL, w.HANDLE)
    wait = bind(kernel, "WaitForSingleObject", w.DWORD, w.HANDLE, w.DWORD)
    exit_code = bind(kernel, "GetExitCodeProcess", w.BOOL, w.HANDLE, c.POINTER(w.DWORD))
    terminate = bind(kernel, "TerminateProcess", w.BOOL, w.HANDLE, w.UINT)
    left = metrics(76)
    x = left - 8000
    exe = str(app / "NovaGame.exe")
    log = out / (label + ".log")
    print(label, flush=True)
    process = Process()
    code = w.DWORD()
    started = time.perf_counter_ns()
    info = dict(argv=[exe], cwd=str(app), x=x, left=left)
    try:
        with open(os.devnull, "rb") as stdin, log.open("xb") as stdout:
            handles = [msvcrt.get_osfhandle(f.fileno()) for f in (stdin, stdout)]
            for handle in handles:
                os.set_handle_inheritable(handle, True)
            startup = Startup(cb=c.sizeof(Startup), x=x, y=10, flags=0x105, show=4,
                              stdin=handles[0], stdout=handles[1], stderr=handles[1])
            checked(create(exe, c.create_unicode_buffer(f'"{exe}"'), None, None, True, 0x08000000,
                           None, str(app), c.byref(startup), c.byref(process)))
            info["pid"] = process.pid
            checked(close(process.thread))
            if not missing_game:
                drive(process, user, wait, log, keys, left)
            require(wait(process.handle, 10000) == 0, "Game did not shut down")
            checked(exit_code(process.handle, c.byref(code)))
            info["exit"] = code.value
    finally:
        if process.handle:
            if wait(process.handle, 0) == 258:
                terminate(process.handle, 1)
                wait(process.handle, 5000)
                info["forcedStop"] = True
            close(process.handle)
        info["wallNs"] = time.perf_counter_ns() - started
        with (out / "commands.jsonl").open("a", encoding="utf-8") as stream:
            print(json.dumps(dict(info, label=label, stdout=log.name, stderr=log.name)), file=stream)
    return {**info, **validate(log.read_text(encoding="utf-8"), code.value, process.pid, receipt,
                               keys, missing_game)}
