"""Unpack both development trials, run the apphosts without an SDK, and test their input and pixels."""
from __future__ import annotations

import argparse
import ctypes
import json
import os
from pathlib import Path, PurePosixPath
import subprocess
import sys
from unittest.mock import patch
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parent))
from build import CASES, ROOT, digest, inventory, require, save
from bundle import LABELS, SIZES
from capture import disjoint, pinned, _Desktop
from flight_case import exercise
from ui_case import tap
from window import Window


def extract(packages, record, game, dest):
    """Only use the pinned trial archive in an all-new directory."""
    name = game + "-S3-win-x64.zip"
    archive = packages / name
    spec = record["archive"]
    require(not dest.exists() and name == spec["file"] and digest(archive) == spec["pin"], "unexpected ZIP")
    with zipfile.ZipFile(archive) as reader:
        names = reader.namelist()
        require(len(names) == len(set(k.casefold() for k in names)) == spec["files"], "wrong member set")
        for path in names:
            p = PurePosixPath(path)
            require(path.startswith(game + "/") and path == str(p) and ".." not in p.parts and
                    ":" not in path and "\\" not in path and all(k.rstrip(". ") == k for k in p.parts),
                    "bad archive path")
        dest.mkdir(parents=True)
        reader.extractall(dest)
    folder = dest / game
    trial = pinned(folder / "trial.json", record["manifest"])
    require(trial["profile"] == "development-trial" and trial["game"] == game, "bad trial")
    files = dict(trial["files"], **{"trial.json": record["manifest"]})
    require(inventory(folder) == files and all((folder / f).is_file() for f in
            ("delivery/catalog.json", "play.json", game + ".exe", "runtime/host/fxr/10.0.16/hostfxr.dll")),
            "bad extraction")
    return folder, trial, files


def check_clock(game, folder, log, env):
    path = log / "dotnet.log"
    stamp = _Desktop().input_stamp()
    child = subprocess.run([folder / (game + ".exe"), "--check-play"], cwd=log, capture_output=True,
                           timeout=45, env=dict(env, DOTNET_HOST_TRACE="1", DOTNET_HOST_TRACEFILE=str(path)))
    (log / "stdout.log").write_bytes(child.stdout)
    (log / "stderr.log").write_bytes(child.stderr)
    require(stamp == _Desktop().input_stamp(), "desktop input changed")
    require(child.returncode == 0 and not child.stderr, (child.returncode, child.stderr))
    start, result, closed = [json.loads(line) for line in child.stdout.splitlines()]
    require(start["passive"] and (start["width"], start["height"]) == SIZES[game] and not start["separate"] and
            result["frames"] == 120 and result["lastTicket"] >= 120 and result["stopReason"] is None and
            closed["closed"], result)
    trace = path.read_text(encoding="utf-8-sig").casefold()
    for key in ("host/fxr/10.0.16/hostfxr.dll", "shared/Microsoft.NETCore.App/10.0.16/coreclr.dll"):
        library = str(folder / "runtime" / key).casefold()
        # Some Win32 host trace sinks replace non-ASCII display text with '?'.
        # The module snapshot below still requires the original Unicode path and file hash.
        rendered = library.encode("ascii", "replace").decode()
        require(any("loaded library from " + value in trace for value in (library, rendered)),
                "apphost did not load private " + key)
    return dict(start=start, result=result)


class Installed(Window):
    def __init__(self, game, folder, trial, log):
        job = dict(profile="pack", case=CASES[game][0], sessionPin=trial["sessionPin"])
        play = json.loads((folder / "play.json").read_bytes())
        require((play["width"], play["height"]) == SIZES[game] and not play["passive"] and
                (play["art"], play["directory"], play["out"]) == ("art", "delivery", ".") and
                play["contentPin"] == trial["files"]["delivery/catalog.json"] and
                play["buildId"] == trial["files"]["Game.Factory.dll"], "bad game settings")
        options = dict(play, art=str(folder / "art"), directory=str(folder / "delivery"), out=str(log), passive=True)
        self.configure(game, job, trial["buildPin"], log, [folder / (game + ".exe")], options)


def port(win):
    left, center, edge = (108, 612), (324, 612), (404, 612)
    ground = win.frame("ground")
    require(ground["view"]["drawn"]["width"] == 378, "English width")
    tap(win, "english-edge", edge, 0)
    zh = tap(win, "chinese", left, 1)
    require(zh["view"]["chinese"] and zh["view"]["drawn"]["width"] == 420, "Chinese width")
    tap(win, "outside", (408, 612), 0)
    for round_number in (1, 2):
        name = str(round_number)
        launch = tap(win, "launch-" + name, edge, 2)
        require(launch["view"]["launched"] and launch["view"]["drawn"]["width"] == 378, "launch failed")
        for i in range(60):
            dt = (i + 1) * 1_000_000_000 // 120 - i * 1_000_000_000 // 120
            air = win.frame(f"air-{name}-{i}", dt, sample=i in (0, 30, 59))
        require(air["view"]["height"] == 1 and air["view"]["plume"]["emitted"] > 0, "plume")
        tap(win, "air-miss-" + name, edge, 0)
        en = tap(win, "english-" + name, left, 1)
        require(not en["view"]["chinese"] and en["view"]["height"] == 1, "air language")
        down = tap(win, "land-" + name, center, 2, elapsed=125_000_000)
        require(0 < down["view"]["height"] < 1 and not down["view"]["launched"], "not descending")
        tap(win, "language-" + name, left, 1)
        for i in range(3):
            end = win.frame(f"fall-{name}-{i}", 125_000_000)
        require(end["view"]["height"] == 0 and end["view"]["drawn"]["width"] == 420, "landing")
    return dict(edge=edge, launches=2, landings=2, editedWidth=420, otherWidth=378)


def check_modules(win, game, folder, files, log):
    modules = win._api.snapshot(win.pid)
    exe = folder / (game + ".exe")
    # The shared module filter only includes the historical NovaGame.exe.
    process = win._api.open(0x1000, False, win.pid)  # QUERY_LIMITED_INFORMATION
    require(process and win._child.pid == win.pid, "missing child")
    try:
        path = ctypes.create_unicode_buffer(32768)
        size = win._api.filename(process, None, path, len(path))
        require(0 < size < len(path) and Path(win._child.args[0]) == exe == Path(path.value), "wrong apphost")
        modules[exe.name.lower()] = path.value
    finally:
        win._api.close(process)
    for key in ("coreclr.dll", "hostfxr.dll", "hostpolicy.dll"):
        loaded = Path(modules[key])
        relative = loaded.relative_to(folder)
        require(digest(loaded) == files[relative.as_posix()], "different loaded module " + key)
    require({"dxgi.dll", "d3d12.dll"} <= modules.keys(), "missing Direct3D")
    save(log / "modules.json", modules)


def run(args):
    disjoint(ROOT, args.trials, args.out)
    data = pinned(args.trials / "trials.json", args.pin)
    require(not args.out.exists(), "use a fresh verification directory")
    args.out.mkdir(parents=True)
    env = {key: os.environ[key] for key in ("SystemRoot", "TEMP", "TMP", "USERPROFILE", "LOCALAPPDATA")}
    env.update(PATH=str(Path(env["SystemRoot"]) / "System32"), DOTNET_MULTILEVEL_LOOKUP="0",
               DOTNET_DISABLE_GUI_ERRORS="1")
    results = {}
    for game in CASES:
        folder, trial, files = extract(args.trials, data[game], game, args.out / (LABELS[game] + " 解压"))
        log = args.out / ("run-" + game)
        log.mkdir()
        clock = check_clock(game, folder, log, env)
        with patch.dict(os.environ, env, clear=True), Installed(game, folder, trial, log / "client") as win:
            result = exercise(win, True) if game == "Starfall" else port(win)
            check_modules(win, game, folder, files, log)
        require(inventory(folder) == files, "game wrote to trial")
        results[game] = dict(clock=clock, result=result, frames=win.seq, sessionPin=trial["sessionPin"],
                             files=inventory(log))
    save(args.out / "verified.json", dict(games=results, pin=args.pin))
    return dict(ok=True, pin=digest(args.out / "verified.json"), games={k: v["result"] for k, v in results.items()})


if __name__ == "__main__":
    from proof_args import Pin
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for key in ("trials", "out"):
        parser.add_argument("--" + key, type=lambda s: Path(s).resolve(), required=True)
    parser.add_argument("--pin", required=True, action=Pin)
    print(json.dumps(run(parser.parse_args())))
