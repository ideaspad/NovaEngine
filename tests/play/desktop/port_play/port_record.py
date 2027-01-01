"""Recompute Starport preview evidence from messages, process records, draws and client pixels."""
from __future__ import annotations

import json
from pathlib import Path
import re

from port_check import CANVAS, DIVISOR, MS100, Flight, check, prompt, require


def _lifetime(folder, trace, expected, forced):
    start, health, frames = trace["start"], trace["health"], trace["frames"]
    host, identity = start["host"], start["identity"]
    _, module, manifest = expected
    require(all(re.fullmatch(r"[a-f0-9]{64}", s) for s in (module, manifest))
            and (start["version"], host["moduleSha256"], host["manifestSha256"]) == tuple(expected)
            and (health["version"], health["moduleSha256"], health["manifestSha256"]) == tuple(expected)
            and health["recovery"] == start["recovery"] and health["entry"] == "Project.Game"
            and start["pid"] == identity["runtimeId"] == trace["pid"] == health["pid"] > 0
            and health["application"] == start["application"] == "starport"
            and health["profile"] == start["profile"] == "preview"
            and health["baselineSha256"] == host["baselineSha256"]
            and identity["buildId"] == manifest and identity["session"] == start["session"]
            and re.fullmatch(r"[a-f0-9]{32}", start["session"]), "wrong preview or business identity")
    require((start["logicalWidth"], start["logicalHeight"], start["divisor"]) == (*CANVAS, DIVISOR)
            and (start["width"], start["height"]) == (540, 900) and start["passive"] is True
            and start["foregroundSeen"] is False and not start["activations"]
            and start["phaseX"] == start["phaseY"] == 0 and not trace["queries"] and not trace.get("error")
            and not trace.get("closeError"), "unexpected session, transform, or window failure")
    require(Path(start["saveRoot"]) == Path(trace["local"]) / "Nova/starport/preview"
            and trace["healthPin"] == check.pin(folder / "health.json")
            and health == json.loads((folder / "health.json").read_bytes())
            and health["submission"] == frames[0]["receipt"]["completion"], "unrelated first frame")
    for probe in (trace["probe"], trace["probeEnd"]):
        pins = probe["modulePins"]
        require(probe["profile"] == "preview" and probe["pid"] == start["pid"]
                and {"dxgi.dll", "d3d12.dll", "coreclr.dll", "novadirectpreview.dll", "novasurface.dll"}
                <= probe["modules"].keys() and pins["nova.desktop.dll"] == host["sha256"]
                and pins["starport.exe"] == trace["exePin"] and all(
                    pins[k] == trace["probe"]["modulePins"][k] for k in ("novasurface.dll", "novadirectpreview.dll"))
                and probe["ports"] == dict(tcp4=0, tcp6=0, udp4=0, udp6=0), "changed process or open endpoints")

    for name in ("commands.txt", "replies.jsonl", "input.json", "window.log", "health.json"):
        require(trace["logs"][name] == check.pin(folder / name), "changed log " + name)
    commands = (folder / "commands.txt").read_bytes().splitlines()
    replies = (folder / "replies.jsonl").read_bytes().splitlines()
    if forced:
        require(trace["forcedStop"] is True and not trace["closed"] and trace["returncode"] != 0
                and frames[-1]["observed"] < trace["killNs"] < trace["endNs"]
                and "exit" not in trace, "expected termination after a restricted-state press")
    else:
        require(trace["closed"] is True and not trace.get("forcedStop") and trace["returncode"] == 0
                and trace["exit"]["closed"] and trace["exit"]["frames"] == len(frames)
                and commands.pop() == b"stop" and json.loads(replies.pop()) == trace["exit"], "incomplete shutdown")
    setup = json.loads((folder / "input.json").read_bytes())
    require((setup["width"], setup["height"], setup["divisor"]) == (*CANVAS, DIVISOR)
            and setup["phaseX"] == setup["phaseY"] == 0 and setup["passive"] is True,
            "changed capture configuration")
    extra = {"origin", "dpi", "activations", "foregroundSeen", "floating", "requestedFloating"}
    require({k: v for k, v in start.items() if k not in extra} == json.loads(replies.pop(0)),
            "changed startup record")
    extra = {"clientMouse", "observed", "file", "screen", "mouse", "utc", "name"}
    for f, msg, response in zip(frames, commands, replies, strict=True):
        require({k: v for k, v in f.items() if k not in extra} == json.loads(response), "changed frame response")
        require(json.loads(msg) == dict(op="step", number=f["number"], elapsed=f["requestedElapsed"],
                                        sample=f["sample"], dropReadback=False, disconnect=False), "wrong step")


def audit(folder: Path, expected, route):
    path = folder / "capture.json"
    trace = json.loads(path.read_bytes())
    frames, start = trace["frames"], trace["start"]
    require(len(frames) == len(route.steps), "wrong route length")
    _lifetime(folder, trace, expected, route.key == "reverse-stop")
    check._timeline(trace, route, DIVISOR)
    art = [check.pin(check.ART / f"{n:02}.png") for n in range(16)]
    require(start["host"]["imagePins"] == art, "different art")
    flight = Flight()
    previous = observed = cancel = sequence = 0
    milestones = {}
    for i, (step, f) in enumerate(zip(route.steps, frames, strict=True), 1):
        try:
            require(f["ok"] and f["number"] == f["frame"] == i and f["session"] == start["session"]
                    and f["name"] == step.name and f["observed"] > observed and f["sample"] is step.sample
                    and f["elapsed"] == step.ns and f["clock"] == flight.clock + step.ns
                    and f["requestedElapsed"] == (MS100 if step.focus else step.ns), "step identity or timing")
            observed = f["observed"]
            require(f["imagePins"] == art and f["contentRevision"] == start["identity"]["contentRevision"]
                    and not f["reloadError"] and not f["changedImages"] and not f["refresh"]
                    and not f["faulted"] and not f["dropReadback"] and not f["disconnect"], "unexpected refresh/fault")
            check._input(step, f["edges"], f["held"])
            cancel += int(step.focus)
            require(f["cancelCount"] == cancel, "unexpected input cancellation")
            r = f["receipt"]
            require(f["gpu"] == r and r["submitted"] == r["readback"] == r["presented"] == 1
                    and r["completion"] > previous and r["records"] * 10 == len(f["rows"])
                    and r["frame"] > 0 and r["device"] > 0 and r["epoch"] > 0, "missing device receipt")
            previous = r["completion"]
            item = flight.observe(i, step, f)
            sequence += int(bool(step.action))
            check._journal(folder, step, f, start, sequence)
            if step.sample:
                require(f["filename"] == f"{i:05}.rgba" and f["file"] == step.name + ".ppm", "different picture")
                picture = check.sample(folder, f, CANVAS, DIVISOR, step.slots, item["rocketY"], False)
                if flight.show_prompt:
                    picture["prompt"] = prompt((folder / "output" / f["filename"]).read_bytes(), step.zh)
                milestones[step.name] = dict(item, frame=i, picture=picture, pixels=f["screen"],
                                              observed=observed, submission=previous)
            else:
                require(not f["filename"] and not f["sha256"], "unexpected readback")
        except (IndexError, KeyError, TypeError, ValueError) as error:
            raise ValueError(f"{route.key} #{i} {step.name}: {error}") from error
    return dict(capturePin=check.pin(path), session=start["session"], healthPin=trace["healthPin"],
                version=start["version"], hostPin=start["host"]["sha256"], exePin=trace["exePin"],
                baselinePin=start["host"]["baselineSha256"], revision=start["identity"]["contentRevision"],
                pid=start["pid"], launchNs=trace["launchNs"], endNs=trace["endNs"], saveRoot=start["saveRoot"],
                frames=len(frames), actions=sequence, samples=len(milestones), requests=flight.requests,
                landings=flight.landings, milestones=milestones)
