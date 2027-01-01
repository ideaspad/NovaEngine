"""Audit the interaction and drawing evidence for one original Starport viewport."""
from __future__ import annotations

from dataclasses import dataclass, field
from hashlib import sha256
import json
import math
from pathlib import Path
from struct import pack

from itinerary import MS100, Route, SIZES, Step, require
from screen import ART, inspect_plume, sample, trajectory


def pin(file):
    return sha256(file.read_bytes()).hexdigest()


def draw_pin(rows):
    return sha256(pack(f"<{len(rows)}I", *rows)).hexdigest()


def _targets(canvas, targets, rows, placement):
    width, height = canvas
    scale = min(width / 1080, height / 1800)
    require(len(targets) == 2, "expected two controls on the displayed frame")
    for i, control in enumerate(("language", "flight")):
        button = targets[i]
        require(button["id"] == button["action"] == control and button["generation"] > 0, "control identity")
        rect = (width * (.25 + .5*i) - 189*scale, height * .85 - 76*scale, 378*scale, 152*scale)
        require(all(abs(button[key] - expected) < .01 for key, expected in
                    zip(("x", "y", "width", "height"), rect)), "wrong button rectangle")
    require(targets[1]["source"]["address"]["placements"] == [placement], "wrong button source")
    require([rows[i+7] for i in range(0, len(rows), 10) if 7 <= rows[i+8] <= 14] == [7, 9, 11],
            "wrong control draw order")


def _input(step, edges, held):
    mouse = step.mouse
    require(held is bool(mouse and mouse[0] == "down"), "pointer capture flag")
    if mouse is None or mouse[0] == "late":
        require(not edges, "an unrequested or expired edge reached the game")
        return
    require(len(edges) == 1, "expected exactly one edge")
    e = edges[0]
    require((e["kind"], e["code"], e["x"], e["y"]) ==
            (2 if mouse[0] == "down" else 3, 1, *mouse[1:])
            and e["hasPosition"] is True and e["injected"] is False, "wrong input edge")


def _timeline(trace, route, divisor):
    # In particular, "ignored" is only useful evidence if a late release
    # really was sent before the empty edge list was observed.
    rows = iter(trace["steps"])
    previous = trace["launchNs"]

    def take(kind, **expected):
        nonlocal previous
        row = next(rows, None)
        require(row and row["action"] == kind and previous <= row["beginNs"] <= row["endNs"]
                and all(row[k] == v for k, v in expected.items()), "missing or misordered " + kind)
        previous = row["endNs"]
        return row

    for step, f in zip(route.steps, trace["frames"], strict=True):
        if step.focus:
            take("focus", message=8)
        if step.mouse:
            kind, x, y = step.mouse
            cx, cy = x // divisor, y // divisor
            take(kind, x=x, y=y, clientX=cx, clientY=cy)
            require(f["mouse"] == [kind, x, y] and f["clientMouse"] == [kind, cx, cy], "changed pointer")
        else:
            require(f["mouse"] is None and f["clientMouse"] is None, "unexpected pointer")
        require(previous <= f["observed"], "frame precedes requested input")
        previous = f["observed"]
        if step.sample:
            row = take("capture", file=f["file"], sha256=f["screen"])
            require(row["beginNs"] <= row["observedNs"] <= row["endNs"], "stale client capture")
    require(next(rows, None) is None and previous <= trace["endNs"], "unexpected extra event")


def _ownership(step, state, before):
    require(state["measures"] == {"chinese": int(step.zh), "launched": int(step.flying)},
            "business measures disagree with flight")
    # The request that owns one effect must survive unrelated changes:
    # switching language during descent cannot replace the landing request.
    for action, key in (("language", "lastLanguageRequest"), ("flight", "lastFlightRequest")):
        if step.action != action:
            previous = before["state"][key] if before else None
            require(state[key] == previous, "lost or reassigned " + action + " request")
    held = 0
    if step.mouse and step.mouse[0] == "down":
        _, x, y = step.mouse
        for index, rect in enumerate(before["targets"], 1):
            if rect["x"] <= x < rect["x"] + rect["width"] and rect["y"] <= y < rect["y"] + rect["height"]:
                held = index
        edge, = state["routes"]
        require(edge["consumed"] is bool(held) and (edge["control"] or 0) == held, "wrong pressed control")
    require(state["holding"] == held, "stale or missing press")


@dataclass
class Flight:
    canvas: tuple[int, int]
    clock: int = 0
    burning: int = 0
    steps: int = 0
    landed: int = 0
    previous: dict | None = None
    requests: dict = field(default_factory=dict)
    steady: list = field(default_factory=list)
    sparks: list = field(default_factory=list)
    drops: list = field(default_factory=list)
    requested: int = 0
    peak: int = 0

    def exhaust(self, plume, rows, measured):
        # No interval in these schedules lands exactly on the 440 ms expiry.
        # Coarse 100 ms steps can bunch births together in the 48-slot pool.
        self.sparks = [(birth, ordinal) for birth, ordinal in self.sparks if self.clock - birth < 440_000_000]
        for ordinal in range(self.requested + 1, self.burning * 92 // 10**9 + 1):
            self.requested = ordinal
            if len(self.sparks) < 48:
                self.sparks.append((self.clock, ordinal))
            else:
                self.drops.append(self.clock)
        self.peak = max(self.peak, len(self.sparks))
        require(plume["capacity"] == 48 and plume["elapsedNs"] == self.clock and plume["steps"] == self.steps
                and plume["requested"] == self.requested and plume["emitted"] == self.requested - len(self.drops)
                and plume["dropped"] == len(self.drops) and plume["live"] == measured["live"] == len(self.sparks),
                "emission count, capacity loss or expiry mismatch")
        w, h = self.canvas
        drawn = inspect_plume.quads(rows)[3:-2]
        for (birth, ordinal), particle in zip(self.sparks, drawn, strict=True):
            trajectory(particle, ordinal, (self.clock - birth) / 1e9, w/2,
                       measured["nozzle"], min(w / 1080, h / 1800))

    def interaction(self, step, state, decision):
        actions = {"language": (1, "chinese"), "flight": (2, "launched")}
        routes = state["routes"]
        mouse = step.mouse
        expected = int(bool(mouse and mouse[0] != "late"))
        require(len(routes) == expected, "message and UI route differ")
        if expected:
            edge = routes[0]
            require(edge["pointer"] == 1 and edge["down"] is (mouse[0] == "down")
                    and (edge["x"], edge["y"]) == mouse[1:] and edge["activated"] is bool(step.action),
                    "UI routing or activation")
        if not step.action:
            require(not decision and state["clicked"] == 0 and not state["decisions"],
                    "unexpected game decision")
            return
        control, measure = actions[step.action]
        previous = self.previous["state"]
        target = self.previous["targets"][control-1]
        down, = previous["routes"]
        require(down["down"] and not down["activated"] and down["consumed"] and edge["consumed"]
                and down["gesture"] == edge["gesture"] > 0 and down["control"] == edge["control"] == control
                and target["generation"] == edge["generation"] == down["generation"]
                and previous["holding"] == control and state["holding"] == 0, "unpaired gesture or stale binding")
        require(target["x"] <= mouse[1] < target["x"] + target["width"]
                and target["y"] <= mouse[2] < target["y"] + target["height"], "outside presented target")
        require(state["clicked"] == edge["action"] == control and state["decisions"] == [decision]
                and decision["accepted"] is True and decision["action"] == decision["target"] == step.action
                and decision["reason"] == "accepted" and decision["feedback"] is True
                and decision["measure"] == measure and decision["before"] == int(previous[measure])
                and decision["after"] == int(state[measure]) != decision["before"], "business action mismatch")
        request = decision["request"]
        require(request and request not in self.requests, "missing or reused request")
        owner = "lastLanguageRequest" if control == 1 else "lastFlightRequest"
        require(state[owner] == request, "request does not own state")
        self.requests[request] = step.name

    def check(self, index, step: Step, observation, rows, submission):
        width, height = self.canvas
        scale = min(width / 1080, height / 1800)
        state = observation["state"]
        before = self.previous
        self.clock += step.ns
        self.burning += step.ns if step.flying else 0
        self.steps += int(step.ns != 0)
        if before:
            for key in ("world", "load"):
                require(before[key] == observation[key] > 0, "instance changed")
            require(before["state"]["activeRevision"] == state["activeRevision"], "content revision changed")
            if before["state"]["height"] > 0 and step.height == 0:
                self.landed = index
        require(state["presentedVersion"] == index and state["presentedSubmission"] == submission
                and state["inputVersion"] == (0 if step.focus else index-1), "presentation version")
        require(state["chinese"] is step.zh and state["launched"] is step.flying and
                state["language"] == ("zh-CN" if step.zh else "en"), "language or direction")
        grounded = step.height == 0 and not step.flying
        require(state["grounded"] is grounded and state["lastLanding"] == self.landed
                and state["landings"] == int(self.landed > 0), "instant, missing or premature landing")
        require(abs(state["height"] - step.height / 25) < 1e-5 and
                abs(state["time"] - self.clock / 1e9) < .00002, "altitude or elapsed time")
        # Position comes from the frozen checkpoints, not the height read from the game.
        k = step.height
        lift = height * (75 - 2*k) * k*k / (5 * 25**3)
        center = .51 * height - lift + scale * 6 * math.sin(3 * self.clock / 1e9)
        require(abs(state["rocketY"] - center) < .01 and abs(state["rocketX"] - width/2) < .01 and
                abs(state["nozzle"] - center - scale * 111) < .01, "rocket or nozzle position")
        require(step.slots == tuple(rows[i] for i in range(8, len(rows), 10) if 7 <= rows[i] <= 14),
                "title or button texture mismatch")
        active, role = state["active"], int(step.zh and grounded)
        placement = "18" if role else "16"
        require(active["width"] == 378 and active["state"] == role and active["placement"] == placement,
                "wrong Chinese ground-only placement")
        _targets(self.canvas, observation["targets"], rows, placement)
        self.interaction(step, state, observation["decision"])
        _ownership(step, state, before)

        steady = step.name.startswith("hz120-") and int(step.name[6:]) > 120
        measured = inspect_plume.meter(rows, width, height, steady=steady)
        require(abs(measured["shipY"] - center) < .01, "drawn rocket differs from target trajectory")
        plume = state["plume"]
        self.exhaust(plume, rows, measured)
        if steady:
            self.steady.append((measured["left"], measured["right"]))
        if before and step.ns == 0:
            require(before["state"]["plume"] == plume, "zero-time action advanced exhaust")
        self.previous = observation
        return dict(rocketY=measured["shipY"], nozzle=measured["nozzle"], p=state["height"],
                    aboveFloor=lift, landed=self.landed, particles=measured["live"],
                    clockNs=self.clock, slots=step.slots, version=index, steady=steady)


def _lifecycle(folder, trace, app):
    start, health, probe = trace["start"], trace["health"], trace["probe"]
    require(start["pid"] == trace["pid"] == health["pid"] == probe["pid"] and trace["closed"] is True
            and trace["returncode"] == 0 and trace["exit"]["frames"] == len(trace["frames"])
            and not trace["queries"] and not trace.get("error") and not trace.get("forcedStop"),
            "unrelated process or incomplete session")
    require(pin(folder / "health.json") == trace["healthPin"] and
            json.loads((folder / "health.json").read_bytes()) == health
            and health["submission"] == trace["frames"][0]["receipt"]["completion"],
            "missing first business frame")
    require(start["application"] == health["application"] == "starport" and
            start["profile"] == health["profile"] == probe["profile"] == "preview"
            and start["version"] == health["version"] == "A" and health["entry"] == "Project.Game"
            and trace["exePin"] == app["exe"] and health["moduleSha256"] == app["business"]
            and health["manifestSha256"] == app["manifest"] and health["baselineSha256"] == app["baseline"],
            "different Starport installation")
    identity = start["identity"]
    require(identity["session"] == start["session"] and identity["runtimeId"] == start["pid"]
            and identity["buildId"] == app["manifest"] and start["host"]["baselineSha256"] == app["baseline"],
            "disconnected business identity")
    modules = {"starport.exe": "exe", "nova.desktop.dll": "desktop",
               "novasurface.dll": "surface", "novadirectpreview.dll": "preview"}
    for snapshot in (probe, trace["probeEnd"]):
        require(snapshot["pid"] == start["pid"] and snapshot["profile"] == "preview"
                and {"dxgi.dll", "d3d12.dll", "coreclr.dll"} <= snapshot["modules"].keys()
                and all(snapshot["modulePins"][k] == app[v] for k, v in modules.items()),
                "missing or changed native modules")
    for name in ("commands.txt", "replies.jsonl", "input.json", "window.log", "health.json"):
        require(trace["logs"][name] == pin(folder / name), "changed log " + name)
    commands = (folder / "commands.txt").read_bytes().splitlines()
    replies = (folder / "replies.jsonl").read_bytes().splitlines()
    require(len(commands) == 1 + len(trace["frames"]) and len(replies) == len(commands)+1 and
            commands[-1] == b"stop" and json.loads(replies[-1]) == trace["exit"], "incomplete exchange")
    require(all(start[k] == v for k, v in json.loads(replies[0]).items()), "different launch")
    for frame, command, reply in zip(trace["frames"], commands[:-1], replies[1:-1], strict=True):
        require(all(frame[k] == v for k, v in json.loads(reply).items()), "different frame reply")
        require(json.loads(command) == dict(op="step", number=frame["number"], elapsed=frame["requestedElapsed"],
                                             sample=frame["sample"], dropReadback=False, disconnect=False),
                "different frame request")


def _journal(folder, step, frame, initial, seq):
    identity = initial["identity"]
    session = identity["session"]
    require(frame["latestSeq"] == seq and frame["session"] == session and
            len(frame["history"]) == int(bool(step.action)), "wrong command sequence")
    if not step.action:
        return
    row, = frame["history"]
    receipt = row["receipt"]
    aliases = {"session": "session", "buildId": "build", "contentRevision": "revision",
               "runtimeId": "id", "generation": "runtimeGeneration", "mountGeneration": "mount"}
    require(all(row[key] == identity[key] == receipt[alias] for key, alias in aliases.items())
            and receipt["applicationBuild"] == initial["host"]["moduleSha256"]
            and row["execution"] == "applied" and row["business"] == "known" and row["result"] == "ok",
            "wrong action identity or business status")
    require(receipt["readback"] == "available" and not receipt["redrawn"] and not receipt["simulatedLoss"]
            and receipt["tags"] == frame["rows"][7::10]
            and (receipt["width"], receipt["height"]) == (initial["logicalWidth"], initial["logicalHeight"])
            and all(receipt[key] == frame["receipt"][key] for key in ("device", "epoch", "records")),
            "action did not present original game output")
    # The original pilot predates draw digests and storage-failure flags.
    if "drawSha256" in receipt or "storageFailure" in receipt:
        require(receipt["drawSha256"] == draw_pin(frame["rows"]), "changed draw packet")
    require(row["op"] == "query" and row["role"] == "read" and row["phase"] == "done" and
            row["seq"] == seq and row["session"] == session and row["state"] == frame["observation"] and
            row["command"] == step.action and receipt["frame"] == frame["number"] and
            receipt["submission"] == receipt["present"] == frame["receipt"]["completion"],
            "action not linked to presented command")
    require(receipt["file"] == f'{frame["number"]}.rgba' and receipt["sha256"] == frame["sha256"] and
            pin(folder / "output" / session / receipt["file"]) == receipt["sha256"],
            "changed command image")


def review(folder: Path, route: Route, application):
    path = folder / "capture.json"
    trace = json.loads(path.read_bytes())
    initial = trace["start"]
    width, height = route.canvas
    divisor = SIZES[route.size]
    require((initial["logicalWidth"], initial["logicalHeight"], initial["divisor"]) == (*route.canvas, divisor)
            and initial["phaseX"] == initial["phaseY"] == 0 and initial["passive"] is True
            and (initial["width"], initial["height"]) == (width//divisor, height//divisor), "wrong viewport")
    host = initial["host"]
    require(host["sha256"] == application["desktop"] and host["moduleSha256"] == application["business"]
            and host["manifestSha256"] == application["manifest"], "different installed host/module")
    images = [pin(ART / f"{i:02}.png") for i in range(16)]
    require(len(trace["frames"]) == len(route.steps), "wrong number of frames")
    require(len(initial["session"]) == 32 and all(c in "0123456789abcdef" for c in initial["session"]),
            "invalid session key")
    _lifecycle(folder, trace, application)
    _timeline(trace, route, divisor)
    game = Flight(route.canvas)
    previous = observed = cancel = 0
    samples, milestones = {}, {}
    for i, (step, f) in enumerate(zip(route.steps, trace["frames"], strict=True), 1):
        try:
            require(f["ok"] and f["number"] == f["frame"] == i and f["session"] == initial["session"]
                    and f["sample"] is step.sample and f["name"] == step.name and f["observed"] > observed,
                    "missing or duplicate step")
            observed = f["observed"]
            require(f["elapsed"] == step.ns and f["clock"] == game.clock + step.ns and
                    f["requestedElapsed"] == (MS100 if step.focus else step.ns), "wrong clock")
            require(f["imagePins"] == images and f["contentRevision"] == initial["identity"]["contentRevision"]
                    and not f["reloadError"] and not f["refresh"] and not f["changedImages"] and not f["faulted"],
                    "image changed or host failure")
            _input(step, f["edges"], f["held"])
            r = f["receipt"]
            require(f["gpu"] == r and r["submitted"] == r["readback"] == r["presented"] == 1
                    and r["completion"] > previous and r["records"] * 10 == len(f["rows"])
                    and r["frame"] > 0 and r["device"] > 0 and r["epoch"] > 0, "unconfirmed presentation")
            previous = r["completion"]
            require(f["cancelCount"] == cancel + int(step.focus), "unexpected input cancellation")
            cancel = f["cancelCount"]
            item = game.check(i, step, f["observation"], f["rows"], previous)
            _journal(folder, step, f, initial, len(game.requests))
            if step.sample:
                samples[step.name] = sample(folder, f, route.canvas, divisor, step.slots,
                                            item["rocketY"], item["steady"])
                milestones[step.name] = dict(item, submission=previous, screen=f["screen"], gpu=f["sha256"],
                                              observed=observed)
            else:
                require(not f["filename"] and not f["sha256"], "unexpected picture")
        except (KeyError, IndexError, ValueError, TypeError) as err:
            raise ValueError(f"{route.key} #{i} {step.name}: {err}") from err
    result = dict(captureSha256=pin(path), healthPin=trace["healthPin"], local=sha256(trace["local"].encode()).hexdigest(),
                  session=initial["session"], pid=initial["pid"], viewport=route.canvas,
                  divisor=divisor, frames=len(route.steps), lastSubmission=previous, sampleCount=len(samples),
                  clockNs=game.clock, decisions=game.requests, landingFrame=game.landed, pictures=samples,
                  milestones=milestones, firstObserved=trace["frames"][0]["observed"], lastObserved=observed)
    if route.key == "plume" or route.key.endswith("-steady"):
        require(len(game.steady) == 120 and sum("exhaust" in row for row in samples.values()) == 4,
                "missing 120 Hz middle or readback sample")
        warm = route.key == "plume"
        require(game.requested == (230 if warm else 184) and game.drops == ([533_333_333] if warm else []),
                "unexpected drop pattern")
        result["exhaust"] = dict(frames=240, durationNs=2*10**9, checked=120,
                                 warmupNs=500_000_000 if warm else 0, peak=game.peak,
                                 requested=game.requested, emitted=game.requested-len(game.drops),
                                 dropTimesNs=game.drops,
                                 minimum=[min(side) for side in zip(*game.steady)])
    return result
