"""Observe one foreground Nova player. No control over the application or its display."""
from __future__ import annotations

import argparse
from contextlib import ExitStack
import csv
import ctypes as c
from datetime import datetime
from hashlib import sha256
from io import StringIO
import json
import math
from pathlib import Path, PureWindowsPath
from runpy import run_path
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


def display_stamp(row, stamp):
    """PresentMon v1 QPC nanoseconds plus display latency. Never interpolate."""
    require(row["Dropped"] in ("0", "1"), "unknown presentation")
    if row["Dropped"] == "1":
        return None
    wait = float(row["msUntilDisplayed"])
    require(math.isfinite(wait * 1e6) and wait >= 0, "invalid display latency")
    mode = row["PresentMode"].strip()
    if wait == 0 or not mode or "unknown" in mode.lower():
        return None
    return stamp + round(wait * 1e6)


def read_csv(raw, trace, frequency, start_ns):
    """PresentMon 2.6.1 --v1_metrics --qpc_time. One visible swap chain only."""
    return _read_csv(raw, trace, frequency, start_ns, scaled_proof=None)


def _read_csv(raw, trace, frequency, start_ns, scaled_proof):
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
    previous = None
    for row in reader:
        require(None not in row and None not in row.values() and int(row["ProcessID"]) == trace["pid"]
                and row["Application"].lower() == exe, "row from another process or partial CSV")
        require(row["Runtime"] == "DXGI" and row["Dropped"] in ("0", "1"), "unknown presentation")
        stamp = int(row["QPCTime"]) * 1_000_000_000 // frequency
        require(start_ns <= stamp <= round(trace["end"] * 1e9), "row outside process interval")
        if scaled_proof or stamp < close_ns:
            chains.add(int(row["SwapChainAddress"], 16))
            require(len(chains) == 1 and min(chains) > 0, "multiple or missing swap chains")
        if scaled_proof:
            require(previous is None or previous < stamp, "non-increasing Present QPC")
            previous = stamp
        if stamp >= close_ns:
            tail += 1
            continue
        calls.append(stamp)
        mode = row["PresentMode"]
        modes[mode] = modes.get(mode, 0) + 1
        if row["Dropped"] == "1":
            dropped += 1
            continue
        shown = display_stamp(row, stamp)
        if shown is None:
            unknown += 1
            continue
        displays.append(shown)
    require(len(calls) >= 2, "no complete Present interval")
    # Never infer a visible swap chain from the divisor or the presence of DXGI rows.
    display = None
    invalid = scaled_proof and (any(a >= b for a, b in zip(displays, displays[1:]))
                                or any(d > round(trace["end"] * 1e9) for d in displays))
    if (trace["divisor"] == 1 or scaled_proof) and not unknown and not invalid:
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


def _preview_identity(trace, capture, files):
    """Verify a normal zero-argument preview without assuming a pack save path or module set."""
    player = run_path(str(Path(__file__).resolve().parents[2] / "flow/player/verify_player.py"))
    folder = Path(capture).resolve().parent
    exe = PureWindowsPath(trace["argv"][0])
    local = PureWindowsPath(trace["local"])
    env = trace["childEnv"]
    require(trace["ok"] is True and trace["closeRequested"] is True and type(trace["exitCode"]) is int
            and not {"error", "closeError", "forcedStop", "session"}.intersection(trace)
            and all(type(trace[k]) is int and trace[k] > 0 for k in ("pid", "hwnd"))
            and exe.is_absolute() and exe.parent == PureWindowsPath(trace["app"])
            and local.is_absolute() and not local.is_relative_to(exe.parent)
            and env["LOCALAPPDATA"] == trace["local"] and env["DOTNET_MULTILEVEL_LOOKUP"] == "0"
            and PureWindowsPath(trace["saveRoot"]) == local / "Nova/starport/preview"
            and not PureWindowsPath(trace["cwd"]).is_relative_to(exe.parent), "unexpected preview launch")
    require(trace["healthFile"] == "health.json", "wrong preview receipt file")
    health = player["_read"](player["_file"](folder, "health.json", trace["healthPin"]))
    require(health == trace["health"] and health["schema"] == "nova.business.health.v1"
            and health["entry"] == "Project.Game" and type(health["submission"]) is int and health["submission"] > 0
            and all(player["_pin"](health[k]) for k in ("moduleSha256", "manifestSha256", "baselineSha256"))
            and datetime.fromisoformat(trace["startedUtc"]) <= datetime.fromisoformat(health["startUtc"])
            <= datetime.fromisoformat(health["confirmUtc"]) <= datetime.fromisoformat(trace["endedUtc"]),
            "invalid preview health")
    require(not player["_file"](folder, "stderr.log", trace["stderr.log"]), "preview error output")
    player["_file"](folder, "stdout.log", trace["stdout.log"])
    require(len(trace["observations"]) >= 2 and 0 <= trace["start"] <= trace["ready"], "missing preview scope")
    previous = trace["ready"]
    runtime = {"coreclr.dll", "clrjit.dll", "hostfxr.dll", "hostpolicy.dll"}
    for row in trace["observations"]:
        paths = {k: PureWindowsPath(v) for k, v in row["modules"].items()}
        pins = {k: files.get(path.relative_to(exe.parent).as_posix())
                for k, path in paths.items() if path.is_relative_to(exe.parent)}
        require(row["pid"] == trace["pid"] and row["profile"] == "preview"
                and previous <= row["start"] <= row["time"] <= trace["closeTime"]
                and row["ports"] == dict(tcp4=0, tcp6=0, udp4=0, udp6=0)
                and all(p.is_absolute() and ".." not in p.parts and k == p.name.lower() for k, p in paths.items())
                and paths.get("starport.exe") == exe and "clr.dll" not in paths
                and {"dxgi.dll", "d3d12.dll"} <= paths.keys() - pins.keys()
                and runtime <= pins.keys() and all(paths[k].is_relative_to(exe.parent / "runtime") for k in runtime)
                and pins == row["modulePins"] and all(player["_pin"](pin) for pin in pins.values()),
                "unexpected preview modules or endpoints")
        previous = row["time"]


def _visible_binding(trace, visible, expected, *, capture=None):
    """Bind the installed A host separately from the selected business version."""
    require(isinstance(visible, dict) and set(visible) == {"build", "pin", "out", "pixels_pin"},
            "expected independently pinned build and pixels")
    health = trace["health"]
    profile = trace["profile"]
    verify_profile(trace, profile)
    require(health["application"] == "starport"
            and tuple(trace["canvas"]) == (1080, 1800) and tuple(trace["size"]) == (540, 900)
            and trace["divisor"] == 2, "expected scaled Starport")
    raw = (Path(visible["build"]) / "build.json").read_bytes()
    pixels = (Path(visible["out"]) / "pixels.json").read_bytes()
    require(digest(raw) == visible["pin"] and digest(pixels) == visible["pixels_pin"],
            "different build or pixels")
    build = json.loads(raw)
    evidence = json.loads(pixels)
    files = build["files"]
    require(build["schema"] == "nova.application.build.v1" and build["name"] == "Starport"
            and build["project"] == "starport" and build["profile"] == profile
            and build["target"] == "windows-x64" and build["backend"] == "D3D12"
            and build["business"] == "A" and evidence.get(profile) == visible["pin"]
            and set(evidence).intersection(PLAYER_SCHEMA) == {profile}, f"different Starport {profile}")
    require(trace["exePin"] == files["Starport.exe"]
            and build["hostPin"] == files["Nova.Desktop.dll"]
            and trace["modulePin"] == build["modulePin"] == files["business/Game.Business.dll"]
            and trace["manifestPin"] == build["manifestPin"] == files["business/manifest.json"]
            and health["baselineSha256"] == build["baselinePin"], "different A installation")
    modules = {name.lower(): files[name] for name in ("Starport.exe", "Nova.Desktop.dll", "NovaSurface.dll")}
    extra = {}
    if profile == "preview":
        direct = files.get("NovaDirectPreview.dll")
        require(direct and evidence.get("directPreview") == direct
                and evidence.get("surface") == files["NovaSurface.dll"], "different preview adapters")
        modules["novadirectpreview.dll"] = direct
        extra["directPreviewPin"] = direct
        if capture is not None:
            _preview_identity(trace, capture, files)
    require(trace["observations"] and all(record["modulePins"].get(k) == pin
            for record in trace["observations"] for k, pin in modules.items()), "wrong loaded player modules")
    original = ("A", trace["modulePin"], trace["manifestPin"])
    version, module, manifest = original if expected is None else expected
    require((version, module, manifest) == (health["version"], health["moduleSha256"], health["manifestSha256"])
            and type(health["generation"]) is int
            and ((version == "A" and (version, module, manifest) == original and health["generation"] == 0)
                 or (version == "B" and module != original[1] and manifest != original[2]
                     and health["generation"] > 0)), "different active business")
    return dict(buildPin=visible["pin"], pixelsPin=visible["pixels_pin"], hostPin=build["hostPin"],
                surfacePin=files["NovaSurface.dll"], baselinePin=build["baselinePin"],
                business=dict(version=version, modulePin=module, manifestPin=manifest), **extra)


def _verify_visible(trace, capture, meta, visible):
    require(not meta.get("compositor") and not meta.get("clientFallback"), "mixed display observers")
    preview = trace["profile"] == "preview"
    require(not preview or "visible" in meta, "missing visible preview observer")
    require(type(meta["frequency"]) is int and type(meta["startNs"]) is int, "invalid QPC clock")
    cmd = meta["command"]
    require(len(cmd) >= 5 and cmd[4].startswith("Nova-PM-")
            and cmd == command(cmd[0], trace["pid"], cmd[4], PureWindowsPath(cmd[-1]).parent),
            "expected per-player PresentMon command")
    expected = None
    if "visible" in meta:
        chosen = meta["visible"]["business"]
        expected = (chosen["version"], chosen["modulePin"], chosen["manifestPin"])
    binding = _visible_binding(trace, visible, expected, capture=capture)
    require("visible" not in meta or meta["visible"] == binding, "changed visible identity")
    desktop = Path(__file__).resolve().parents[1]
    # The player may be a diagnostic without any game screenshots. Only validate
    # the process and loaded modules here. The route verifies its own inputs.
    if not preview:
        player = run_path(str(desktop.parent / "flow/player/verify_player.py"))
        exe = PureWindowsPath(trace["argv"][0])
        player["_identity"](trace, Path(capture).resolve().parent, exe, expected, False)
        player["_observations"](trace, exe, None)
    args = argparse.Namespace(build=Path(visible["build"]), pin=visible["pin"], out=Path(visible["out"]))
    script = "preview_pixels.py" if preview else "pixels.py"
    pixels = run_path(str(desktop / "scaled_player" / script))["replay"](args, visible["pixels_pin"])
    return dict(binding, pixels=pixels)


def report(out, capture, *, profile="pack", visible=None):
    raw = Path(capture).read_bytes()
    trace = json.loads(raw)
    pins = {"capture.json": digest(raw)}
    def read(name):
        data = (out / name).read_bytes()
        pins[name] = digest(data)
        return data

    meta = json.loads(read("observer.json"))
    verify_profile(trace, profile, meta)
    require("visible" not in meta or visible is not None, "visible observer requires independent pins")
    require(trace["ok"] and trace["exitCode"] == 0 and trace["closeRequested"] and
            trace["pid"] == trace["health"]["pid"] and
            trace["health"]["application"] in ("starfall", "starport"), "invalid player capture")
    for key in ("pid", "hwnd", "exePin", "healthPin", "canvas", "size", "divisor"):
        require(meta[key] == trace[key], f"unrelated {key}")
    require(meta["presentMon"] == PRESENTMON and meta["frequency"] > 0 and
            trace["ready"] <= meta["startNs"] / 1e9 < trace["closeTime"] <= trace["end"] and
            all(v == s * trace["divisor"] for s, v in zip(trace["size"], trace["canvas"], strict=True)),
            "observer identity or timing mismatch")
    proof = _verify_visible(trace, capture, meta, visible) if visible is not None else None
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
            pm = _read_csv(read("present.csv"), trace, meta["frequency"], meta["startNs"], proof)
        except (ValueError, csv.Error) as exc:
            problem = str(exc)
    pauses = suspensions(trace)
    extra = dict(suspensionsNs=pauses) if pauses else {}
    if proof:
        extra["visible"] = proof
        if pm and not pm["osDisplay"]:
            problem = "incomplete or invalid display timing"
    if profile == "preview":
        extra.update(profile=profile, playerSchema=trace["schema"])
    if meta.get("compositor"):
        extra["compositor"] = summarize_compositor(json.loads(read("compositor.json")), meta["startNs"],
                                                   round(trace["closeTime"] * 1e9), pauses)
    if meta.get("clientFallback") or (trace["divisor"] != 1 and not meta.get("compositor") and "visible" not in meta):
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
    def __init__(self, window, out, exe, *, compositor=False, profile="pack", visible=None):
        verify_profile(window.trace, profile)
        require(visible is None or not compositor, "mixed display observers")
        self.visible = None
        if visible is not None:
            binding = _visible_binding(window.trace, visible, window.expected_business)
            self.visible = dict(visible)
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
        if self.visible is not None:
            self.meta["visible"] = binding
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
        if self.meta.get("clientFallback") or (not compositor and window.divisor != 1 and self.visible is None):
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
        value = report(self.out, self.window.work / "capture.json", profile=self.profile, visible=self.visible)
        save(self.out / "report.json", value)
        return {**value, "pin": digest((self.out / "report.json").read_bytes())}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--capture", type=Path, required=True)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--profile", choices=PLAYER_SCHEMA, default="pack")
    parser.add_argument("--visible-build", type=Path)
    parser.add_argument("--build-pin")
    parser.add_argument("--pixels", type=Path)
    parser.add_argument("--pixels-pin")
    options = parser.parse_args()
    proof = dict(build=options.visible_build, pin=options.build_pin, out=options.pixels,
                 pixels_pin=options.pixels_pin)
    if all(v is None for v in proof.values()):
        proof = None
    elif not all(proof.values()):
        parser.error("supply --visible-build, --build-pin, --pixels and --pixels-pin together")
    stored = (options.out / "report.json").read_bytes()
    require(digest(stored) == options.pin, "wrong display report")
    computed = report(options.out, options.capture, profile=options.profile, visible=proof)
    require(computed == json.loads(stored), "changed evidence")
    print(json.dumps(computed, indent=2))
