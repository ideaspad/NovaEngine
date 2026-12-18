"""Short Win32/DX12 interactivity check. Only sends messages to its own new process.

Pass --probe for the separate nova_windows_dx12_probe target. Only the probe
reports DXGI presentations and runtime input. The game run is a window smoke test.
"""
import argparse
import ctypes as ct
from ctypes import wintypes as wt
import hashlib
import json
from pathlib import Path
import subprocess
import time


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def check_frames(rows):
    require(rows, "no observed DXGI presents")
    for i, row in enumerate(rows):
        require(row["present"] == i + 1 and row["token"] > 0 and row["epoch"] > 0, "missing presentation")
        require(row["draws"] > 0 and not row["errors"] and not row["fatal"], "invalid draw or device error")
        require(row["dpi"] > 0 and min(row["width"], row["height"]) > 0, "zero surface")
        if row["replay"]:
            require(row["before"] == row["tick"], "redraw changed the simulation tick")
        if i:
            require(row["epoch"] == rows[i - 1]["epoch"] and row["token"] > rows[i - 1]["token"],
                    "stale submission or unplanned device change")
            require(row["tick"] >= rows[i - 1]["tick"], "simulation tick went backwards")
            require(row["surface"] >= rows[i - 1]["surface"], "surface version went backwards")
            if row["surface"] != rows[i - 1]["surface"]:
                require(row["replay"], "missing first redraw on surface change")
    require(any(r["uiDraws"] and r["glyphs"] and r["font"] == 4 for r in rows), "no DirectWrite UI drawing")
    require(rows[-1]["tick"] > rows[0]["tick"], "fixed step did not progress")


def trace(path):
    lines = [line.removesuffix(b"\r") for line in path.read_bytes().split(b"\n")[:-1]]
    return [json.loads(line[11:]) for line in lines if line.startswith(b"NOVA_FRAME ")], lines


def user_api():
    api = ct.WinDLL("user32", use_last_error=True)
    for name, args, result in (
        ("FindWindowExW", (wt.HWND, wt.HWND, wt.LPCWSTR, wt.LPCWSTR), wt.HWND),
        ("GetWindowThreadProcessId", (wt.HWND, ct.POINTER(wt.DWORD)), wt.DWORD),
        ("GetClientRect", (wt.HWND, ct.POINTER(wt.RECT)), wt.BOOL),
        ("ClientToScreen", (wt.HWND, ct.POINTER(wt.POINT)), wt.BOOL),
        ("IsIconic", (wt.HWND,), wt.BOOL),
        ("IsWindowVisible", (wt.HWND,), wt.BOOL),
        ("PostMessageW", (wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM), wt.BOOL),
        ("ShowWindowAsync", (wt.HWND, ct.c_int), wt.BOOL),
        ("SetWindowPos", (wt.HWND, wt.HWND, ct.c_int, ct.c_int, ct.c_int, ct.c_int, wt.UINT), wt.BOOL),
        ("SetProcessDpiAwarenessContext", (wt.HANDLE,), wt.BOOL),
    ):
        fn = getattr(api, name)
        fn.argtypes, fn.restype = args, result
    api.SetProcessDpiAwarenessContext(-4)
    return api


def window(api, pid):
    hwnd = None
    while True:
        hwnd = api.FindWindowExW(None, hwnd, "NovaEngine.D3D12", None)
        if not hwnd:
            return None
        owner = wt.DWORD()
        api.GetWindowThreadProcessId(hwnd, ct.byref(owner))
        if owner.value == pid and api.IsWindowVisible(hwnd):
            return hwnd


def exercise(args, process, result):
    api = user_api()
    stdout = args.output / "stdout.log"

    def wait(stage, predicate, timeout=15):
        result["stages"].append(stage)
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            require(process.poll() is None, f"process ended during {stage}")
            value = predicate()
            if value:
                return value
            time.sleep(0.02)
        raise TimeoutError(stage)

    hwnd = wait("first_visible_window", lambda: window(api, process.pid), 45)

    def post(message, w=0, l=0):
        require(window(api, process.pid) == hwnd, "window identity changed")
        require(api.PostMessageW(hwnd, message, w, l), f"message failed {message:#x}")

    def frame(stage, predicate):
        if args.probe:
            def match():
                rows, _ = trace(stdout)
                return rows[-1] if rows and predicate(rows[-1]) else None
            return wait(stage, match)
        time.sleep(0.35)
        require(process.poll() is None, stage)
        return {}

    def extent():
        rect = wt.RECT()
        require(api.GetClientRect(hwnd, ct.byref(rect)), "missing client area")
        return [rect.right, rect.bottom]

    def point(x, y):
        return (x & 65535) | ((y & 65535) << 16)

    first = frame("initial_frames", lambda r: r["present"] >= 8 and r["uiDraws"] and r["tick"] > 0)
    width, height = extent()
    result["initial"] = [width, height]
    x, y = width // 2 + args.click[0], height // 2 + args.click[1]
    require(0 <= x < width and 0 <= y < height, "click outside client")
    post(0x200, 0, point(x, y))
    post(0x201, 1, point(x, y))
    post(0x202, 0, point(x, y))
    clicked = frame("first_click", lambda r: r["down"] and r["up"] and r["tick"] > first["tick"] + 2)
    if args.require_window_change:
        result["ui_before"] = bytes.fromhex(first["top"]).decode()
        result["ui_after"] = bytes.fromhex(clicked["top"]).decode()
        require(clicked["top"] != first["top"], "top UI window did not change after click")
    mouse = wt.POINT(x, y)
    require(api.ClientToScreen(hwnd, ct.byref(mouse)), "mouse transform failed")
    post(0x20A, 120 << 16, point(mouse.x, mouse.y))
    post(0x100, args.key, 1)
    held = frame("key_and_wheel", lambda r: r["key"] == args.key and r["held"] and r["wheel"])
    if args.require_movement:
        moved = frame("movement", lambda r: r["held"] and r["tick"] > held["tick"]
                      and (r["x"], r["y"]) != (held["x"], held["y"]))
        result["actor_before"] = [held["x"], held["y"]]
        result["actor_after"] = [moved["x"], moved["y"]]
    # Intentionally omit key-up until the first redraw after restoring focus.
    api.ShowWindowAsync(hwnd, 6)
    wait("minimize", lambda: api.IsIconic(hwnd))
    if args.probe:
        wait("hidden", lambda: b"NOVA_HIDDEN 1" in trace(stdout)[1])
        before = len(trace(stdout)[0])
        time.sleep(0.2)
        require(len(trace(stdout)[0]) == before, "presented while minimized")
    api.ShowWindowAsync(hwnd, 9)
    wait("restore", lambda: not api.IsIconic(hwnd))
    restored = frame("restore_redraw", lambda r: r["present"] > held["present"] and
                     r["focusLosses"] > held["focusLosses"] and not r["held"])
    if args.probe:
        rows, lines = trace(stdout)
        require(b"NOVA_HIDDEN 0" in lines, "no resume transition")
        require(len(rows) > before and rows[before]["replay"] and not rows[before]["held"], "bad resume frame")
    post(0x100, args.key, 1)
    frame("first_key_after_restore", lambda r: r["present"] > restored["present"] and r["held"])
    post(0x101, args.key, 0xC0000001)
    released = frame("key_up", lambda r: not r["held"])
    require(api.SetWindowPos(hwnd, None, 0, 0, 960 if width != 944 else 1024, 640, 0x4006), "resize failed")
    result["resized"] = wait("resize", lambda: extent() if extent() != [width, height] else None)
    resized = frame("resize_redraw", lambda r: [r["width"], r["height"]] == result["resized"]
                    and r["surface"] > released["surface"])
    frame("final_frames", lambda r: r["present"] >= resized["present"] + 12)
    post(0x10)
    require(process.wait(timeout=15) == 0, "unclean exit")
    if args.probe:
        rows, lines = trace(stdout)
        require(b"NOVA_EXIT 0" in lines, "no clean shutdown marker")
        check_frames(rows)
        result["presented"] = len(rows)
        result["build"] = next(line.decode()[11:] for line in lines if line.startswith(b"NOVA_BUILD "))
        if args.build_id:
            require(result["build"] == args.build_id, "unexpected embedded package build ID")
        result["final"] = rows[-1]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--click", nargs=2, type=int, default=(0, 0), help="physical offset from client center")
    parser.add_argument("--key", type=int, default=68)
    parser.add_argument("--probe", action="store_true")
    parser.add_argument("--require-window-change", action="store_true")
    parser.add_argument("--require-movement", action="store_true")
    parser.add_argument("--build-id", help="expected embedded package build ID for the probe")
    args = parser.parse_args()
    probe_checks = args.require_window_change or args.require_movement or args.build_id
    require(1 <= args.key <= 255 and (args.probe or not probe_checks), "invalid input options")
    args.output = args.output.resolve()
    require(not args.output.is_relative_to(Path(__file__).resolve().parents[3]), "use an external output directory")
    args.output.mkdir(parents=True, exist_ok=False)
    exe = args.exe.resolve(strict=True)
    result = {"passed": False, "probe": args.probe, "exe": str(exe), "click": args.click, "key": args.key,
              "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(), "stages": []}
    process = None
    try:
        with (args.output / "stdout.log").open("xb") as stdout, (args.output / "stderr.log").open("xb") as stderr:
            process = subprocess.Popen([str(exe)], cwd=args.output, stdout=stdout, stderr=stderr,
                                       creationflags=subprocess.CREATE_NO_WINDOW)
            exercise(args, process, result)
            result["passed"] = True
    except Exception as error:
        result["error"] = repr(error)
    finally:
        if process is not None:
            if process.poll() is None:
                api = user_api()
                hwnd = window(api, process.pid)
                if hwnd:
                    api.PostMessageW(hwnd, 0x10, 0, 0)
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
                    result["forced_exit"] = True
            result["exit_code"] = process.returncode
        (args.output / "report.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(json.dumps(result))
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
