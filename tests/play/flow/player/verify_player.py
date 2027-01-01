"""Offline checks for a player capture. Pixel meaning and business decisions belong to each game."""
from __future__ import annotations

import argparse
from datetime import datetime
import hashlib
import json
import math
from pathlib import Path, PureWindowsPath
import re


def _check(test, reason):
    if not test:
        raise ValueError(reason)


def _pin(value):
    return isinstance(value, str) and re.fullmatch(r"[a-f0-9]{64}", value)


def _time(value):
    return type(value) in (int, float) and math.isfinite(value) and value >= 0


def _read(data):
    def unique(pairs):
        fields = dict(pairs)
        _check(len(fields) == len(pairs), "duplicate evidence key")
        return fields
    return json.loads(data, object_pairs_hook=unique)


def _file(work, name, pin=None):
    file = work / name
    _check(file.resolve(strict=True).parent == work and file.is_file(), f"missing local file {name}")
    data = file.read_bytes()
    if pin is not None:
        _check(hashlib.sha256(data).hexdigest() == pin, f"digest mismatch {name}")
    return data


def _identity(run, work, exe, expected_business, expected_forced_stop):
    _check(run["schema"] == "nova.play.player.v1" and run["profile"] == "pack" and run["ok"] is True
           and type(expected_forced_stop) is bool and type(run["exitCode"]) is int
           and all(field not in run for field in ("error", "closeError")), "unfinished player run")
    _check(type(run["pid"]) is int and run["pid"] > 0 and type(run["hwnd"]) is int and run["hwnd"] > 0
           and len(run["argv"]) == 1 and exe.suffix.lower() == ".exe" and exe.is_absolute()
           and exe.parent == PureWindowsPath(run["app"]), "invalid process")
    _check(all(_pin(run[key]) for key in ("exePin", "manifestPin", "modulePin", "healthPin")), "missing pin")
    original = ("A", run["modulePin"], run["manifestPin"])
    expected = original if expected_business is None else expected_business
    _check(type(expected) is tuple and len(expected) == 3 and type(expected[0]) is str
           and re.fullmatch(r"[A-Za-z0-9]{1,64}", expected[0]) and all(_pin(pin) for pin in expected[1:])
           and (expected == original if expected[0] == "A" else
                expected[1] != original[1] and expected[2] != original[2]), "invalid business expectation")
    if expected_forced_stop:
        _check(expected[0] == "B" and run.get("forcedStop") is True and run["closeRequested"] is False
               and run["exitCode"] == 1, "missing intentional B shutdown")
    else:
        _check("forcedStop" not in run and run["closeRequested"] is True and run["exitCode"] == 0,
               "unfinished player run")
    env = run["childEnv"]
    local = PureWindowsPath(run["local"])
    save = PureWindowsPath(run["saveRoot"])
    _check(local.is_absolute() and not local.is_relative_to(exe.parent)
           and env["LOCALAPPDATA"] == run["local"] and env["DOTNET_MULTILEVEL_LOOKUP"] == "0"
           and not PureWindowsPath(run["cwd"]).is_relative_to(exe.parent)
           and save == local / "Nova" / exe.stem.lower() / "pack", "incorrect save or working directory")
    _check(run["healthFile"] == "health.json", "unexpected receipt name")
    health = _read(_file(work, run["healthFile"], run["healthPin"]))
    _check(health == run["health"] and health["schema"] == "nova.business.health.v1"
           and health["pid"] == run["pid"] and health["entry"] == "Project.Game"
           and health["application"] == exe.stem.lower() and health["profile"] == "pack"
           and type(health["submission"]) is int and health["submission"] > 0
           and _pin(health["baselineSha256"])
           and (health["version"], health["moduleSha256"], health["manifestSha256"]) == expected,
           "wrong business receipt")
    _check(datetime.fromisoformat(run["startedUtc"]) <= datetime.fromisoformat(health["startUtc"])
           <= datetime.fromisoformat(health["confirmUtc"]) <= datetime.fromisoformat(run["endedUtc"]),
           "health outside process lifetime")
    _check(_file(work, "stderr.log", run["stderr.log"]) == b"", "player error output")
    _file(work, "stdout.log", run["stdout.log"])


def _observations(run, exe, app):
    records = run["observations"]
    _check(len(records) >= 2, "missing startup or exit scope")
    baseline = None
    if app is not None:
        root = Path(app).resolve(strict=True)
        if root.is_file():
            _check(root.name.lower() == exe.name.lower(), "wrong executable name")
            root = root.parent
        _file(root, exe.name, run["exePin"])
        business = root / "business"
        manifest = _read(_file(business, "manifest.json", run["manifestPin"]))
        _file(business, "Game.Business.dll", run["modulePin"])
        _check(manifest["version"] == "A" and manifest["moduleSha256"] == run["modulePin"]
               and manifest["baselineSha256"] == run["health"]["baselineSha256"]
               and manifest["baseline"]["profile"] == "pack"
               and manifest["baseline"]["application"] == run["health"]["application"], "different installation")
        baseline = manifest["baseline"]["files"]
    point = run["ready"]
    runtime = {"coreclr.dll", "clrjit.dll", "hostfxr.dll", "hostpolicy.dll"}
    for record in records:
        _check(record["pid"] == run["pid"] and record["profile"] == "pack"
               and all(type(value) is int for value in record["ports"].values()) and
               record["ports"] == dict(tcp4=0, tcp6=0, udp4=0, udp6=0), "unexpected process or active endpoint")
        _check(_time(record["start"]) and _time(record["time"]) and
               point <= record["start"] <= record["time"] <= run["closeTime"], "invalid sample time")
        point = record["time"]
        paths = {name: PureWindowsPath(path) for name, path in record["modules"].items()}
        pins = record["modulePins"]
        _check(all(path.is_absolute() and ".." not in path.parts and name == path.name.lower() for name, path in paths.items()),
               "module name mismatch")
        local = {name: path for name, path in paths.items() if path.is_relative_to(exe.parent)}
        _check(paths.get(exe.name.lower()) == exe and pins.get(exe.name.lower()) == run["exePin"]
               and paths.get("novasurface.dll") == exe.parent / "NovaSurface.dll"
               and {"dxgi.dll", "d3d12.dll"} <= paths.keys() - local.keys() and runtime <= local.keys()
               and all(local[k].is_relative_to(exe.parent / "runtime") for k in runtime)
               and not ({"novadirectpreview.dll", "clr.dll"} & paths.keys())
               and set(local) == set(pins) and all(_pin(pin) for pin in pins.values()), "incomplete module scope")
        if baseline is not None:
            for name, path in local.items():
                rel = path.relative_to(exe.parent)
                _check(".." not in rel.parts and baseline.get(rel.as_posix()) == pins[name],
                       f"module not in installation {name}")
                file = root.joinpath(*rel.parts)
                _check(file.resolve(strict=True).is_relative_to(root), "external module path")
                with file.open("rb") as fp:
                    _check(hashlib.file_digest(fp, "sha256").hexdigest() == pins[name], f"module changed {name}")


def _steps(run, work):
    width, height = run["size"]
    scale = run["divisor"]
    _check(all(type(n) is int and 0 < n <= 32767 for n in (scale, width, height))
           and [width * scale, height * scale] == run["canvas"], "inconsistent geometry")
    aw, ah = run["available"]
    cw, ch = run["canvas"]
    _check(aw >= width and ah >= height and not any(
        cw % i == ch % i == 0 and cw // i <= aw and ch // i <= ah for i in range(1, scale)),
           "nonstandard scale")
    names, files = set(), set()
    edges, held, minimized, late = 0, False, False, False
    point = run["observations"][0]["time"]
    deferred = run.get("captureStorage") == "after-close"
    written = run["closeTime"]
    for step in run["steps"]:
        name, op = step["name"], step["op"]
        _check(re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_.-]{0,126}", name)
               and name.lower() not in names and "error" not in step, "invalid or repeated event")
        names.add(name.lower())
        _check(_time(step["start"]) and _time(step["time"]) and point <= step["start"] <= step["time"]
               <= run["observations"][-1]["start"], f"event outside process scope {name}")
        point = step["time"]
        _check(not minimized or op == "restore", "interaction with minimized window")
        if op == "capture":
            _check("writeError" not in step and deferred == ("buffered" in step), "incomplete capture record")
            if deferred:
                phases = [step.get(k) for k in ("start", "flushed", "pixelStart", "time", "checked", "buffered")]
                _check(all(_time(t) for t in phases) and phases == sorted(phases)
                       and phases[-1] <= run["observations"][-1]["start"], f"invalid sample phases {name}")
                point = phases[-1]
                _check(_time(step.get("writeStart")) and _time(step.get("writeEnd"))
                       and written <= step["writeStart"] <= step["writeEnd"] <= run["end"],
                       f"invalid capture write interval {name}")
                written = step["writeEnd"]
            header = f"P6\n{width} {height}\n255\n".encode("ascii")
            _check(step["file"] == name + ".ppm", "capture name mismatch")
            data = _file(work, step["file"], step["sha256"])
            _check(data.startswith(header) and len(data) == step["bytes"] == len(header) + 3*width*height,
                   f"invalid P6 {name}")
            files.add(step["file"])
        elif op == "minimize":
            _check(step["minimized"] is True and step["foreground"] is False
                   and step["heldBefore"] is held, "minimize not witnessed")
            late, held, minimized = late or held, False, True
        elif op == "restore":
            _check(minimized and step["minimized"] is False and step["foreground"] is True
                   and step["heldAfter"] is False, "restore not witnessed")
            minimized = False
        else:
            _check(op in ("down", "up", "cancel") and step["message"] == {"down":513, "up":514, "cancel":31}[op]
                   and step["flags"] == int(op == "down") and step["heldBefore"] is held
                   and step["heldAfter"] is (op == "down"), "invalid input sequence")
            _check(op != "up" or held or late, "release with no matching press")
            late, held = op == "cancel" and (late or held), op == "down"
            if op != "cancel":
                x, y = step["point"]
                _check(type(x) is int and type(y) is int and 0 <= x < width*scale and 0 <= y < height*scale,
                       "point outside canvas")
                client = [min(n-1, (p+scale//2)//scale) for p, n in ((x, width), (y, height))]
                _check(step["client"] == client and step["logical"] == [n*scale for n in client],
                       "sampled point mismatch")
                edges += 1
    _check(not minimized and files and files == {file.name for file in work.glob("*.ppm")}, "missing or extra P6")
    # Older captures have only the workstation idle timeout. When focus
    # timing is present bind each observation to its own transition.
    idle = run.get("idle", [])
    if any({"foregroundAt", "focusedAt", "pendingFocus"} & row.keys() for row in idle):
        periods = [(run["start"], run["ready"])]
        periods.extend((step["start"], step["time"]) for step in run["steps"] if step["op"] == "restore")
        _check(len(periods) == len(idle), "missing focus transition")
        for (start, end), row in zip(periods, idle):
            foreground, focus, pending = row.get("foregroundAt"), row.get("focusedAt"), row.get("pendingFocus", 0)
            _check(_time(foreground) and _time(focus) and start <= foreground <= focus <= end
                   and type(pending) is int and pending >= 0, "invalid focus transition")
    return len(files), edges


def verify(work, app=None, *, expected_business=None, expected_forced_stop=False):
    """The optional app argument compares on-disk files to their observed hashes."""
    work = Path(work).resolve(strict=True)
    data = _file(work, "capture.json")
    run = _read(data)
    exe = PureWindowsPath(run["argv"][0])
    _identity(run, work, exe, expected_business, expected_forced_stop)
    _check(all(_time(run[key]) for key in ("start", "ready", "closeTime", "end")) and
           run["start"] <= run["ready"] <= run["closeTime"] <= run["end"], "bad lifetime")
    _observations(run, exe, app)
    count, edges = _steps(run, work)
    return dict(ok=True, file="capture.json", pin=hashlib.sha256(data).hexdigest(), frames=count, edges=edges,
                process=run["pid"], modulePin=run["modulePin"], compared=app is not None)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("work", type=Path)
    parser.add_argument("--app", type=Path)
    opts = parser.parse_args()
    print(json.dumps(verify(opts.work, opts.app), sort_keys=True))
