"""Short Win32/DX12 interactivity check. Only sends messages to its own new process.

Pass --probe for the separate nova_windows_dx12_probe target. Only the probe
reports DXGI presentations and runtime input. The game run is a window smoke test.
Use --probe --validation only with the isolated development validation host.
"""
import argparse
import ctypes as ct
from ctypes import wintypes as wt
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def check_frames(rows, validation=False):
    require(rows, "no observed DXGI presents")
    changes = 0
    for i, row in enumerate(rows):
        changed = bool(i and row["epoch"] != rows[i - 1]["epoch"])
        expected = rows[i - 1]["present"] + 1 if i and not changed else 1
        require(row["present"] == expected and row["token"] > 0 and row["epoch"] > 0, "missing presentation")
        require(row["draws"] > 0 and not row["errors"] and not row["fatal"], "invalid draw or device error")
        require(row["dpi"] > 0 and min(row["width"], row["height"]) > 0, "zero surface")
        if row["replay"]:
            require(row["before"] == row["tick"], "redraw changed the simulation tick")
        if validation:
            require(row["manifestLoaded"] == 1 and row["rebindCount"] == changes + int(changed),
                    "manifest not loaded or rebind missing")
        if i:
            if changed:
                changes += 1
                require(validation and changes == 1 and row["replay"] and not row["held"]
                        and row["tick"] == rows[i - 1]["tick"],
                        "unplanned device change or invalid first redraw")
                for key in ("presCatalogMounted", "presRecords", "presMaterials", "presSpine", "presCompute"):
                    require(row[key] == rows[i - 1][key], f"presentation state lost: {key}")
            else:
                require(row["token"] > rows[i - 1]["token"], "stale submission")
            require(row["tick"] >= rows[i - 1]["tick"], "simulation tick went backwards")
            require(row["surface"] >= rows[i - 1]["surface"], "surface version went backwards")
            if row["surface"] != rows[i - 1]["surface"]:
                require(row["replay"], "missing first redraw on surface change")
    require(any(r["uiDraws"] and r["glyphs"] and r["font"] == 4 for r in rows), "no DirectWrite UI drawing")
    require(rows[-1]["tick"] > rows[0]["tick"], "fixed step did not progress")
    require(changes == int(validation), "missing device recovery")
    if validation:
        new_rows = [row for row in rows if row["epoch"] == rows[-1]["epoch"]]
        first_input = next((r for r in new_rows if r["held"] and r["tick"] > new_rows[0]["tick"]), None)
        require(first_input and any(not r["held"] and r["tick"] > first_input["tick"] for r in new_rows),
                "no key press/release after recovery")


def check_audits(rows, lines):
    """Bind both teardown audits to the actual presented device generations."""
    audits = [json.loads(line[len(b"NOVA_AUDIT "):]) for line in lines if line.startswith(b"NOVA_AUDIT ")]
    epochs = list(dict.fromkeys(row["epoch"] for row in rows))
    require(len(epochs) == 2 and [a["epoch"] for a in audits] == epochs, "missing or stale device audit")
    for index, audit in enumerate(audits):
        require(all(audit[k] == 1 for k in ("validation", "complete", "clean")), "incomplete audit")
        require(all(audit[k] == 0 for k in ("errors", "warnings", "leaks", "blocks", "allocations", "suppressed")),
                "device validation failed")
        require(audit["presents"] == sum(r["epoch"] == audit["epoch"] for r in rows), "audit count mismatch")
        if index == 0:
            require(audit["reason"] < 0 and audit["dred"] == 1 and
                    audit["breadcrumbHr"] == 0 and audit["pageFaultHr"] == 0, "device removal not observed")
        else:
            require(audit["reason"] == 0, "replacement device failed")
    return audits


def check_timings(lines):
    """Read actual GPU clock ticks on both devices, excluding unavailable frames."""
    # FrameTiming emits completions before the current NOVA_FRAME. Runtime frame IDs
    # span rebinds, unlike the per-device DXGI present counter. Keep isolated
    # timing fragments usable for the unit-level clock conversion checks.
    frames = [json.loads(line[11:]) for line in lines if line.startswith(b"NOVA_FRAME ")]
    require(not any(row.get("sampled") for row in frames), "sparse GPU timing trace")
    next_frame = 1
    seen = set()
    summaries = {}
    for line in lines:
        if line.startswith(b"NOVA_FRAME "):
            next_frame += 1
        if not line.startswith(b"NOVA_GPU_TIME "):
            continue
        sample = json.loads(line[len(b"NOVA_GPU_TIME "):])
        require(isinstance(sample, dict) and all(type(sample.get(k)) is int
                for k in ("device", "frame", "readback", "available")), "invalid GPU timing record")
        device, frame, readback = sample["device"], sample["frame"], sample["readback"]
        key = device, frame
        require(key not in seen and device > 0 and readback > frame > 0, "stale GPU timestamp")
        seen.add(key)
        if frames:
            require(readback == next_frame <= len(frames), "wrong GPU readback frame")
            start, end = frames[frame - 1], frames[readback - 1]
            require(not start["replay"] and not end["replay"], "GPU timing on redraw")
            require(device == start["rebindCount"] + 1 == end["rebindCount"] + 1 and
                    start["epoch"] == end["epoch"], "wrong GPU device generation")
        if sample["available"] == 0:
            require(sample.get("reason") in ("MissingMetric", "UnsupportedBackend", "GpuDisjoint", "DeviceLost",
                    "NoSamples", "Dropped") and not any(k in sample for k in ("ticks", "frequency", "ms")),
                    "invalid missing GPU sample")
            continue
        require(sample["available"] == 1 and "reason" not in sample and
                all(type(sample.get(k)) is int for k in ("ticks", "frequency")) and
                0 <= sample["ticks"] < 2**64 and 0 < sample["frequency"] < 2**64 and
                type(sample.get("ms")) in (float, int) and sample["ms"] >= 0 and
                abs(sample["ms"] - sample["ticks"] * 1000 / sample["frequency"]) <= 1e-6,
                "invalid GPU timestamp")
        stats = summaries.setdefault(sample["device"], {"samples": 0, "first": sample})
        stats["samples"] += 1
    require(len(summaries) == 2, "missing GPU timestamp generation")
    return summaries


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
    if args.probe:
        post(0x8101, args.key)  # same-turn WM_SIZE + WM_KEYUP, without focus loss
    else:
        post(0x101, args.key, 0xC0000001)
        require(api.SetWindowPos(hwnd, None, 0, 0, 960 if width != 944 else 1024, 640, 0x4006), "resize failed")
    result["resized"] = wait("resize", lambda: extent() if extent() != [width, height] else None)
    resized = frame("resize_redraw", lambda r: [r["width"], r["height"]] == result["resized"]
                    and r["surface"] > restored["surface"] and not r["held"])
    if args.probe:
        require(resized["focusLosses"] == restored["focusLosses"], "focus loss masked resize release")
        post(0x100, args.key, 1)
        frame("first_key_after_resize", lambda r: r["held"])
        post(0x101, args.key, 0xC0000001)
        frame("key_up", lambda r: not r["held"])
    if args.validation:
        post(0x8102, int(args.inject_retired_warning))
        rebuilt = frame("device_recovery", lambda r: r["epoch"] != resized["epoch"] and r["uiDraws"])
        post(0x100, args.key, 1)
        pressed = frame("key_after_recovery", lambda r: r["held"] and r["tick"] > rebuilt["tick"])
        if args.require_movement:
            frame("movement_after_recovery", lambda r: r["held"] and r["tick"] > pressed["tick"]
                  and (r["x"], r["y"]) != (pressed["x"], pressed["y"]))
        post(0x101, args.key, 0xC0000001)
        resized = frame("release_after_recovery", lambda r: not r["held"] and r["tick"] > pressed["tick"])
    frame("final_frames", lambda r: r["present"] >= resized["present"] + 12)
    post(0x10)
    status = process.wait(timeout=15)
    if args.inject_retired_warning:
        require(status == 24, "retired warning did not fail validation")
        rows, lines = trace(stdout)
        check_frames(rows, True)
        audits = [json.loads(line[len(b"NOVA_AUDIT "):]) for line in lines if line.startswith(b"NOVA_AUDIT ")]
        result["audits"] = audits
        require(len(audits) == 2 and audits[0]["warnings"] == 1 and not audits[0]["clean"]
                and audits[1]["clean"] and audits[1]["warnings"] == 0, "unexpected negative control trace")
        result["negative_control_observed"] = True
        raise ValueError("intentional retired generation warning rejected")
    require(status == 0, "unclean exit")
    if args.probe:
        rows, lines = trace(stdout)
        require(b"NOVA_EXIT 0" in lines, "no clean shutdown marker")
        check_frames(rows, args.validation)
        if args.validation:
            result["audits"] = check_audits(rows, lines)
            result["gpuTiming"] = check_timings(lines)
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
    parser.add_argument("--validation", action="store_true")
    parser.add_argument("--inject-retired-warning", action="store_true",
                        help="Negative control. Always fails the gate, even if the next device is clean.")
    parser.add_argument("--package-dir", type=Path, help="Directory containing the exported build-manifest.json")
    parser.add_argument("--require-window-change", action="store_true")
    parser.add_argument("--require-movement", action="store_true")
    parser.add_argument("--build-id", help="expected embedded package build ID for the probe")
    args = parser.parse_args()
    probe_checks = args.require_window_change or args.require_movement or args.build_id or args.validation
    require(1 <= args.key <= 255 and (args.probe or not probe_checks), "invalid input options")
    require(not args.validation or args.package_dir, "validation requires --package-dir")
    require(not args.inject_retired_warning or args.validation, "negative control requires --validation")
    args.output = args.output.resolve()
    require(not args.output.is_relative_to(Path(__file__).resolve().parents[3]), "use an external output directory")
    args.output.mkdir(parents=True, exist_ok=False)
    exe = args.exe.resolve(strict=True)
    result = {"passed": False, "probe": args.probe, "exe": str(exe), "click": args.click, "key": args.key,
              "sha256": hashlib.sha256(exe.read_bytes()).hexdigest(), "stages": []}
    process = None
    try:
        env = os.environ.copy()
        if args.package_dir:
            package = args.package_dir.resolve(strict=True)
            manifest_bytes = (package / "build-manifest.json").read_bytes()
            manifest = json.loads(manifest_bytes)
            require(manifest["target"] == "windows" and manifest["capabilityTable"]["gpuBackend"] == "D3D12",
                    "expected Windows D3D12 package")
            require(manifest["buildId"] and (not args.build_id or args.build_id == manifest["buildId"]),
                    "unexpected package build ID")
            args.build_id = manifest["buildId"]
            result["manifestSha256"] = hashlib.sha256(manifest_bytes).hexdigest()
            env["NOVA_WINDOWS_PACKAGE_DIR"] = str(package)
        with (args.output / "stdout.log").open("xb") as stdout, (args.output / "stderr.log").open("xb") as stderr:
            command = [str(exe)] + (["--exercise-local-device-removal"] if args.validation else [])
            process = subprocess.Popen(command, cwd=args.output, env=env, stdout=stdout, stderr=stderr,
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
