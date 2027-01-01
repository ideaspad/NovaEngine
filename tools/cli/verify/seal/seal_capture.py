"""Bind a successful independent run to the process, the installed bytes and two visible frames."""
from datetime import datetime, timedelta
from pathlib import Path
import re

from seal_archive import PREVIEW, parse, read, require, sha


def utc(text):
    value = datetime.fromisoformat(text)
    require(value.utcoffset() == timedelta(0), "expected a UTC timestamp")
    return value


def _basename(name):
    require(isinstance(name, str) and re.fullmatch(r"[a-zA-Z0-9][a-zA-Z0-9_.-]*", name)
            and not name.endswith("."), "invalid capture name")
    return name


def _probes(records, root, capture, game, files):
    selected = {}
    preview = game["profile"] == "preview"
    required = {game["name"].lower() + ".exe", "novasurface.dll",
                "coreclr.dll", "hostfxr.dll", "hostpolicy.dll", "clrjit.dll"}
    require(len(records) >= (1 if preview else 2), "missing process observation")
    last = utc(capture["health"]["confirmUtc"])
    for item in records:
        require(item["pid"] == capture["pid"] and item["profile"] == game["profile"]
                and last <= utc(item["utc"]) <= utc(capture["endedUtc"]),
                "unrelated process")
        last = utc(item["utc"])
        modules, pins = item["modules"], item["modulePins"]
        require({"d3d12.dll", "dxgi.dll"} <= modules.keys() and required <= pins.keys()
                and (PREVIEW.lower() in modules) == preview, "missing graphics, host or private runtime")
        for key, path in modules.items():
            path = Path(path)
            require(path.name.lower() == key and path.is_absolute() and ".." not in path.parts, "module path")
            owned = path.is_relative_to(root)
            require(owned == (key in pins) and (owned or not key.startswith("nova")), "external framework")
            if owned:
                rel = path.relative_to(root).as_posix()
                require(pins[key] == files[rel] and key not in ("d3d12.dll", "dxgi.dll"), "module mismatch")
                selected[rel] = pins[key]
        require(pins.keys() <= modules.keys(), "unobserved module pin")
        if not preview:
            require(item["ports"] == dict(tcp4=0, tcp6=0, udp4=0, udp6=0), "player endpoint observed")
    return selected


def _health(folder, capture, game):
    require(capture["healthFile"] == "health.json", "health record")
    h = parse(read(folder / "health.json", capture["healthPin"]))
    require(h == capture["health"] and h["schema"] == "nova.business.health.v1"
            and type(h["pid"]) is int and h["pid"] == capture["pid"] > 0
            and type(h["submission"]) is int and h["submission"] > 0 and h["attempt"] is None
            and h["recovery"] is None and h["application"] == game["project"]
            and h["profile"] == game["profile"] and h["version"] == game["version"]
            and h["entry"] == game["entry"] and h["moduleSha256"] == game["modulePin"]
            and h["manifestSha256"] == game["manifestPin"] and h["baselineSha256"] == game["baselinePin"],
            "health record does not match the installed application")
    require(utc(capture["startedUtc"]) <= utc(h["startUtc"]) <= utc(h["confirmUtc"]) <= utc(capture["endedUtc"]),
            "health timeline")
    return h


def _pixels(capture, rgba, rgb):
    """Compare the actual client pixels to the measured phase of the original GPU readback."""
    width, height = capture["size"]
    start = capture["start"]
    divisor, x, y = start["divisor"], start["phaseX"], start["phaseY"]
    require(type(divisor) is int and 0 <= x < divisor and 0 <= y < divisor
            and capture["canvas"] == [width * divisor, height * divisor]
            and len(rgba) == 4 * width * height * divisor * divisor, "incomplete RGBA")
    stride = 4 * width * divisor
    for line in range(height):
        row = (line * divisor + y) * stride
        for channel in range(3):
            require(rgba[row + 4*x + channel:row + stride:4*divisor]
                    == rgb[line*width*3 + channel:(line+1)*width*3:3], "window differs from readback")


def _pictures(capture, plan, folder, preview):
    op = "action" if preview else "op"
    pictures = [(i, row) for i, row in enumerate(capture["steps"]) if row[op] == "capture"]
    require(len(pictures) >= 2, "missing window pictures")

    def choose(key, fallback):
        if key not in plan:
            return fallback
        match = [pair for pair in pictures if plan[key] in (pair[1]["file"], Path(pair[1]["file"]).stem)]
        require(len(match) == 1, f"ambiguous {key} picture")
        return match[0]

    first = choose("first", pictures[0])
    require(first == pictures[0] and not any(s[op] in ("down", "up") for s in capture["steps"][:first[0]]),
            "expected the initial visible picture before gameplay")
    valid = choose("valid", next((pair for pair in reversed(pictures)
                                  if pair[1]["sha256"] != first[1]["sha256"]), None))
    require(valid and first[0] < valid[0] and first[1]["sha256"] != valid[1]["sha256"], "no visible change")
    ops = [item[op] for item in capture["steps"][first[0] + 1:valid[0]]]
    require("down" in ops and "up" in ops[ops.index("down") + 1:], "missing real input between frames")
    width, height = capture["size"]
    require(all(type(n) is int and 0 < n <= 32767 for n in (width, height)), "window size")
    header = f"P6\n{width} {height}\n255\n".encode()
    images = {}
    details = {}
    for label, (i, row) in zip(("first", "valid"), (first, valid), strict=True):
        data = read(folder / _basename(row["file"]), row["sha256"])
        require(data.startswith(header) and len(data) == len(header) + width * height * 3, "invalid P6")
        images[label] = data
        meta = dict(step=i, name=Path(row["file"]).stem, pin=row["sha256"])
        if preview:
            matches = [f for f in capture["frames"] if f.get("file") == row["file"]]
            require(len(matches) == 1 and matches[0]["screen"] == row["sha256"], "client picture binding")
            frame = matches[0]
            device = frame["receipt"]
            require(device["presented"] == device["submitted"] == 1 and device == frame["gpu"]
                    and device["readback"] == 1 and device["completion"] > 0, "presentation unconfirmed")
            raw = read(folder / "output" / _basename(frame["filename"]), frame["sha256"])
            _pixels(capture, raw, data[len(header):])
            require(device["vendor"] > 0 and device["adapter"] > 0, "missing device identity")
            meta.update(frame=frame["number"], submission=device["completion"], rgbaPin=frame["sha256"])
            if label == "first":
                require(frame["number"] == 1 and device["completion"] == capture["health"]["submission"],
                        "missing confirmed first frame")
            else:
                require(frame["number"] > 1 and device["completion"] > details["first"]["submission"],
                        "stale feedback frame")
        details[label] = meta
    return images, details


def operation(plan, report_path, capture_path, install, game, files, reference):
    raw = read(capture_path, plan.get("capturePin"), limit=128 << 20)
    summary = read(report_path, plan.get("reportPin"))
    capture, report = parse(raw), parse(summary)
    cases = report.get("runs", report.get("cases"))
    run_pin = sha(raw)
    require(report["ok"] is True and report["game"] == game["name"] and report["profile"] == game["profile"]
            and report["oracle"] == reference and type(cases) is dict
            and sum((case.get("captureSha256") or case.get("capturePin")) == run_pin
                    for case in cases.values()) == 1, "receipt missing from successful report")
    require(Path(capture["app"]) == install and capture["exePin"] == game["executablePin"]
            and not ({"forcedStop", "error", "closeError"} & capture.keys())
            and not any("error" in row for row in capture["steps"]), "failed or unrelated launch")
    health = _health(capture_path.parent, capture, game)
    preview = game["profile"] == "preview"
    exe = install / (game["name"] + ".exe")
    if preview:
        host = capture["start"]["host"]
        require(Path(capture["exe"]) == exe and capture["returncode"] == 0 and capture["closed"] is True
                and capture["start"]["pid"] == capture["pid"] and host["sha256"] == game["hostPin"]
                and host["moduleSha256"] == game["modulePin"] and host["manifestSha256"] == game["manifestPin"]
                and host["baselineSha256"] == game["baselinePin"]
                and capture["frames"][0]["receipt"]["completion"] == health["submission"],
                "preview process binding")
        probes = [capture["probe"]]
    else:
        require(capture["ok"] is True and capture["exitCode"] == 0 and capture["profile"] == "pack"
                and [Path(p) for p in capture["argv"]] == [exe] and capture["modulePin"] == game["modulePin"]
                and capture["manifestPin"] == game["manifestPin"], "a zero-argument player is required")
        probes = capture["observations"]
    libraries = _probes(probes, install, capture, game, files)
    images, pictures = _pictures(capture, plan, capture_path.parent, preview)
    return images, dict(reportPin=sha(summary), capturePin=run_pin, healthPin=capture["healthPin"],
                        startedUtc=health["startUtc"], confirmedUtc=health["confirmUtc"],
                        endedUtc=capture["endedUtc"], firstSubmission=health["submission"],
                        modules=libraries, window=capture["size"], canvas=capture["canvas"], pictures=pictures,
                        adapter=({key: capture["frames"][0]["gpu"][key] for key in ("vendor", "adapter")}
                                 if preview else None))
