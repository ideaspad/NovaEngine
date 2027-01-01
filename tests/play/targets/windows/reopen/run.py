"""Offline CPU rehearsal and opt-in Windows D3D12 surface reopen acceptance."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import ctypes
from ctypes import wintypes
from hashlib import sha256
import json
from pathlib import Path
from runpy import run_path
import shutil
import subprocess
import sys
from time import sleep

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[4]
PLAY = ROOT / "tests/play"
HOST = ROOT / "hosts/windows/application"
FLOW = PLAY / "flow"
BUILD = run_path(str(FLOW / "badge/run.py"))
SDK, execute, environment = (BUILD[k] for k in ("TARGET_SDK", "execute", "_environment"))
GAMES = {"Starfall": ((960, 540), (480, 490)), "Starport": ((1080, 1800), (810, 1530))}
SAMPLES = ("idle", "held", "reopened", "late", "pressed", "playing")


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def digest(path):
    return sha256(path.read_bytes()).hexdigest()


def load(path):
    return json.loads(path.read_bytes())


def save(path, data):
    with path.open("x", encoding="utf8") as stream:
        json.dump(data, stream, indent=2, allow_nan=False)
    return digest(path)


def inventory(folder):
    return {f.relative_to(folder).as_posix(): digest(f) for f in sorted(folder.rglob("*")) if f.is_file()}


def native_sources():
    return [HERE / "Reopen.csproj", HERE / "Reopen.cs", HOST / "Entry.cs", *sorted((HOST / "window").glob("*.cs"))]


def compile_game(root, game, net, source, manifest):
    unit = root / game
    src, pack, program = unit / "src", unit / "app", unit / "bin"
    src.mkdir(parents=True)
    for f in native_sources():
        shutil.copyfile(f, src / f.name)
    for name, pin in manifest["files"].items():
        if not (name == "application.json" or name == "business/Game.Business.dll" or
                name.startswith(("delivery/", "art/")) or
                ("/" not in name and name.endswith(".dll") and name != "Nova.Desktop.dll")):
            continue
        original = source / name
        require(original.resolve(strict=True).is_relative_to(source) and digest(original) == pin,
                f"unexpected installation file {name}")
        (pack / name).parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(original, pack / name)
    execute(root, "build-" + game, net, net, "build", src / "Reopen.csproj", "-c", "Release", "-o", program,
            "--configfile", root / "NuGet.Config", "--disable-build-servers", "-m:1", "-p:UseSharedCompilation=false",
            "-p:ImportDirectoryBuildProps=false", "-p:ImportDirectoryBuildTargets=false",
            "-p:ImportDirectoryPackagesProps=false", "-p:NuGetAudit=false", f"-p:App={pack}")
    for f in ["NovaEffects.dll", "NovaSurface.dll", "business/Game.Business.dll"]:
        shutil.copyfile(pack / f, program / Path(f).name)
    for f in pack.glob("*.dll"):
        require(digest(program / f.name) == digest(f), f"wrong dependency {f.name}")
    return dict(inputs=inventory(pack), host=inventory(program))


def prepare(root, net, matrix, pin):
    require(digest(matrix) == pin, "different build matrix")
    save(root / "global.json", dict(sdk=dict(version=SDK, rollForward="disable")))
    (root / "NuGet.Config").write_bytes(b"<configuration><packageSources><clear/></packageSources></configuration>")
    require(execute(root, "version", net, net, "--version") == SDK, "wrong SDK")
    builds = {}
    for game in GAMES:
        name = game + "-pack"
        src = matrix.parent / name
        path = src / "build.json"
        require(digest(path) == load(matrix)["games"][name]["buildPin"], "wrong pack")
        manifest = load(path)
        require(manifest["name"] == game and manifest["profile"] == "pack" and manifest["target"] == "windows-x64"
                and manifest["backend"] == "D3D12", "not a Windows pack")
        item = compile_game(root, game, net, src / "app", manifest)
        require(item["host"]["Game.Business.dll"] == manifest["modulePin"], "different module")
        builds[game] = dict(build=digest(path), sdk=manifest["sdkPin"], **item)
    require(len({item["sdk"] for item in builds.values()}) == 1, "mixed SDK")
    return dict(sdk=SDK, matrix=pin, net=digest(net), source={f.name: digest(f) for f in native_sources()}, games=builds)


DRIVER = run_path(str(FLOW / "driver/window.py"))
desktop, projected = DRIVER["desktop"], DRIVER["projected"]


def capture(api, stamp, pid, row, work, canvas):
    hwnd, label, divisor = row["hwnd"], row["label"], row["divisor"]
    require(label in SAMPLES and api.owned(hwnd, pid), "unexpected sample")
    origin, size = api.geometry(hwnd)
    require(size == tuple(v // divisor for v in canvas), "different client size")

    def focused():
        require(stamp is not None and stamp == api.input_stamp() and api.owned(hwnd, pid)
                and api.visible(hwnd) and not api.iconic(hwnd) and api.foreground() == hwnd
                and api.geometry(hwnd) == (origin, size), "lost visible client or desktop input")

    if label in ("idle", "reopened"):
        # Use the same one-time placement as the player driver. Never cover
        # another window by changing its order or disabling the capture guard.
        focused()
        area = wintypes.RECT()
        desktop._ok(api.area(0x30, 0, ctypes.byref(area), 0))
        target = api.placement(hwnd, area, size)
        if target != origin:
            focused()
            desktop._ok(api.move(hwnd, None, *target, 0, 0, 0x0015))
            require(api.flush() == 0, "failed to place diagnostic window")
            origin = target

    def visible():
        focused()
        api.unobscured(hwnd, origin, size)

    expected = projected((work / (label + ".rgba")).read_bytes(), canvas, divisor, (0, 0))
    visible()
    require(api.flush() == 0, "DwmFlush failed")
    ticks, bgra = api.pixels(origin, size)
    visible()
    data = desktop._ppm(size, bgra)
    (work / (label + ".ppm")).write_bytes(data)
    require(data == expected, f"different visible client at {label}")
    return dict(label=label, pid=pid, hwnd=hwnd, observedNs=ticks, origin=list(origin), size=list(size), dpi=api.dpi(hwnd),
                sha256=sha256(data).hexdigest())


def exercise(out, build, game, net, live):
    unit = build / game
    work = out / "runs" / game
    work.mkdir(parents=True)
    (work / "save").mkdir()
    cli = [net, unit / "bin/Nova.Desktop.dll", "window" if live else "cpu", unit / "app"]
    api = desktop._Desktop() if live else None
    samples = []
    if api:
        original = desktop._ok(api.awareness(-4))
        stamp = api.input_stamp()
    try:
        with (work / "stderr").open("xb") as errors, (work / "stdout").open("xb") as trace, \
              ThreadPoolExecutor(max_workers=1) as pool, \
              subprocess.Popen(list(map(str, cli)), cwd=work, env=environment(work, net), stdin=subprocess.PIPE,
                               stdout=subprocess.PIPE, stderr=errors, creationflags=subprocess.CREATE_NO_WINDOW) as p:
            try:
                while raw := pool.submit(p.stdout.readline).result(timeout=35):
                    trace.write(raw)
                    trace.flush()
                    row = json.loads(raw)
                    if live and row.get("sample"):
                        samples.append(capture(api, stamp, p.pid, row, work, GAMES[game][0]))
                        p.stdin.write(b"next\n")
                        p.stdin.flush()
                require(p.wait(timeout=10) == 0, f"abnormal process exit, see {work}")
            finally:
                if p.poll() is None:
                    p.kill()
                    p.wait(timeout=10)
                save(work / "process.json", dict(pid=p.pid, code=p.returncode, command=p.args, samples=samples))
    finally:
        if api:
            desktop._ok(api.awareness(original))


def plan(fall):
    yield "initial", 0, 0, 0
    yield "idle", 500, 0, 0
    yield "held", 0, 513, 2
    yield "reopened", 0, 0, 0
    yield "late", 0, 514, 0
    yield "pressed", 0, 513, 2
    yield "release", 0, 514, 3
    yield "duplicate", 0, 514, 0
    for i in range(8):
        yield f"settle{i}", 0, 0, 0
    for i in range(10):
        yield "playing" if i == 9 else f"advance{i}", 25 if fall else 80, 0, 0


def compare(values):
    require(values["idle"] == values["reopened"] == values["late"]
            and values["held"] == values["pressed"]
            and len({values["idle"], values["held"], values["playing"]}) == 3,
            "lost the displayed state, stale press or missing new transition")


def visual_checks(work, game, scale):
    canvas = GAMES[game][0]
    images, buffers = {}, {}
    for label in SAMPLES:
        raw = (work / (label + ".rgba")).read_bytes()
        data = (work / (label + ".ppm")).read_bytes()
        require(data == projected(raw, canvas, scale, (0, 0)), f"different client at {label}")
        images[label] = sha256(data).hexdigest()
        buffers[label] = sha256(raw).hexdigest()
    compare(images)
    compare(buffers)
    if game == "Starfall":
        sys.path.insert(0, str(FLOW / "player_fall"))
        try:
            check = run_path(str(FLOW / "player_fall/pixels.py"))
        finally:
            sys.path.pop(0)

        def frame(name):
            return check["Frame"](work, dict(file=name + ".ppm", sha256=images[name]), canvas)

        check["hangar"](frame("idle"))
        check["flight"](frame("playing"), .25, dict(lives=3, gems=0, shield=True), 336)
    else:
        view = run_path(str(FLOW / "player_port/visual.py"))["View"](*canvas, scale)
        view.inspect((work / "idle.ppm").read_bytes(), "en", False, "ground")
        view.inspect((work / "pressed.ppm").read_bytes(), "en", False, "ground", True)
        view.inspect((work / "playing.ppm").read_bytes(), "en", True, "air")
    return dict(ppm=images, rgba=buffers)


def verify(work, game, live):
    canvas, point = GAMES[game]
    trace = [json.loads(raw) for raw in (work / "stdout").read_bytes().splitlines()]
    meta = load(work / "process.json")
    pid = meta["pid"]
    mode = "window" if live else "cpu"
    head = trace.pop(0)
    require(head["game"] == game.lower() and head["pid"] == pid > 0 and head["mode"] == mode
            and head["thread"] > 0 and head["started"] == 1 and meta["command"][2] == mode
            and meta["code"] == 0 and not (work / "stderr").read_bytes(), "wrong process or input")
    stages = [trace.pop(3), trace.pop()]
    scale = trace[0]["divisor"]
    require(scale == 1 if game == "Starfall" else scale in (1, 2, 3, 4), "unsupported scale")
    commands, epochs, windows = {}, {}, {}
    adapter = None
    count = 0
    for index, (row, expected) in enumerate(zip(trace, plan(game == "Starfall"), strict=True), 1):
        name, ms, message, edge = expected
        generation = 1 if index <= 3 else 2
        hwnd = windows.setdefault(generation, row["hwnd"])
        require((row["label"], row["ms"], row["message"], row["edge"]) == expected and
                row["round"] == generation and row["sequence"] == index and row["held"] is (edge == 2)
                and row["sample"] is (name in SAMPLES) and row["hwnd"] == hwnd and row["divisor"] == scale
                and [row["x"], row["y"]] == [(v + scale // 2) // scale for v in point] and row["count"] > 0,
                f"wrong sequence at {name}")
        if name in SAMPLES:
            commands[name] = row["commands"]
        gpu = row["gpu"]
        if not live:
            require(gpu is None and hwnd == 0, "expected CPU only")
            continue
        if index in (1, 4):
            last = 0
        if not adapter:
            adapter = [gpu["vendor"], gpu["adapter"]]
        require(hwnd and [gpu["vendor"], gpu["adapter"]] == adapter and adapter[0] not in (0, 0x1414)
                and adapter[1] and gpu["device"] > 0 and epochs.setdefault(generation, gpu["epoch"]) == gpu["epoch"] > 0
                and gpu["frame"] == (index if generation == 1 else index - 3)
                and gpu["completion"] > last and gpu["records"] == row["count"] and gpu["drawCalls"] > 0
                and gpu["submitted"] == gpu["readback"] == gpu["presented"] == 1, f"wrong GPU receipt at {name}")
        last = gpu["completion"]
        count += 1
    compare(commands)
    require(stages == [dict(closed=i, hwnd=windows[i], cancel=i == 1, sequence=3 if i == 1 else len(trace))
                       for i in (1, 2)], "missing close or cancellation")
    result = dict(commands=commands, frames=len(trace), gpuFrames=count, adapter=adapter,
                  files={name: digest(work / name) for name in ("process.json", "stdout", "stderr")})
    if live:
        require(epochs[2] > epochs[1] and windows[1] != windows[2], "no new device and window")
        images = visual_checks(work, game, scale)
        prev = 0
        origins = {}
        for label, sample in zip(SAMPLES, meta["samples"], strict=True):
            origin = sample.get("origin")
            require(type(origin) is list and len(origin) == 2 and all(type(v) is int for v in origin)
                    and origins.setdefault(sample["hwnd"], origin) == origin, "client moved during observation")
            require(sample["label"] == label and sample["pid"] == pid and sample["dpi"] > 0
                    and sample["hwnd"] == windows[1 if label in ("idle", "held") else 2]
                    and sample["size"] == [v // scale for v in canvas] and sample["sha256"] == images["ppm"][label]
                    and sample["observedNs"] > prev, "wrong visible client record")
            prev = sample["observedNs"]
        result.update(images=images, epochs=list(epochs.values()), windows=list(windows.values()))
    else:
        require(not meta["samples"], "unexpected CPU observations")
    return result


def validate_build(root, inputs, net):
    require(digest(net) == inputs["net"] and inputs["source"] == {f.name: digest(f) for f in native_sources()},
            "different .NET host or source")
    for game in GAMES:
        unit = root / game
        item = inputs["games"][game]
        require(inventory(unit / "app") == item["inputs"] and inventory(unit / "bin") == item["host"]
                and all(digest(unit / "src" / f.name) == pin for f, pin in
                        ((file, inputs["source"][file.name]) for file in native_sources())), "build changed")


def report(out, live, inputs):
    return dict(schema="nova.play.windows.reopen.v1", live=live, deviceLoss=False, automaticRecovery=False,
                originalLauncher=False, inputs=inputs,
                games={game: verify(out / "runs" / game, game, live) for game in GAMES})


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("action", choices=("prepare", "live", "verify"))
    parser.add_argument("--out", type=Path, required=True)
    for name in ("dotnet", "matrix", "prepared"):
        parser.add_argument("--" + name, type=Path)
    parser.add_argument("--pin", required=True)
    parser.add_argument("--exclusive-desktop", action="store_true")
    args = parser.parse_args()
    out = args.out.resolve()
    path = out / "summary.json"
    live = args.action == "live"
    require(live == args.exclusive_desktop, "live requires --exclusive-desktop")
    if args.action == "verify":
        require(digest(path) == args.pin, "different evidence")
        recorded = load(path)
        live = recorded["live"]
        require(report(out, live, recorded["inputs"]) == recorded, "replay mismatch")
    else:
        net = args.dotnet.resolve(strict=True)
        src = (args.prepared if live else args.matrix.parent).resolve(strict=True)
        require(not out.exists() and not any(out.is_relative_to(base) for base in (ROOT, net.parent, src)),
                "choose a fresh external directory")
        out.mkdir(parents=True)
        build = src if live else out
        if live:
            prior = src / "summary.json"
            require(digest(prior) == args.pin, "different CPU evidence")
            original = load(prior)
            inputs = original["inputs"]
            require(report(src, False, inputs) == original, "bad preparation")
        else:
            inputs = prepare(build, net, args.matrix.resolve(strict=True), args.pin)
        validate_build(build, inputs, net)
        for game in GAMES:
            exercise(out, build, game, net, live)
        validate_build(build, inputs, net)
        recorded = report(out, live, inputs)
        save(path, recorded)
    print(json.dumps(dict(live=live, games=list(GAMES), pin=digest(path),
                          epochs=[item.get("epochs") for item in recorded["games"].values()])))


if __name__ == "__main__":
    main()
