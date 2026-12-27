"""Live development sessions. Keep unmodified replies alongside the assertions."""

import json
from pathlib import Path
import statistics
import sys
import time

QA = Path(__file__).resolve().parents[3] / "tools/qa_cli"
sys.path.insert(0, str(QA))
try:
    import nova_trace
    import trace_catalog
    import trace_images
finally:
    sys.path.pop(0)


def require(value, message):
    if not value:
        raise RuntimeError(message)


def changed(value):
    return ("1" if value[0] != "1" else "2") + value[1:]


def identity(row, catalog):
    return all(row[k] == catalog[k] for k in nova_trace.DIGESTS)


def timing(values):
    if not values:
        return None
    ordered = sorted(values)
    return {"n": len(values), "medianNs": statistics.median(ordered),
            "p99Ns": ordered[(99 * len(values) - 1) // 100], "maxNs": ordered[-1]}


class Driver:
    def __init__(self, exchange, run, target, data, out, log):
        self.log, self.out = log, out
        self.host, self.wire = exchange, None
        self.client = nova_trace.Client(self.send, run=run, target=target)
        self.before, self.after = (trace_catalog.load(data / "out/d" / target / name, target=target)
                                   for name in ("A", "M"))
        # Start with only M. A is restored after a real missing-map query.
        self.client.register(self.after)
        self.move = {key: self.after[key] for key in ("delivery", "sourceMap")}
        self.control = "c"
        self.events = self.images = 0
        self.rtt, self.steps = [], {}
        self.frames, self.views = {}, {}
        self.last = None
        self.first = True

    def send(self, line):
        require(self.wire is None, "unexpected second send")
        self.wire = line
        start = time.perf_counter_ns()
        result = self.host(line)
        self.rtt.append(time.perf_counter_ns() - start)
        return result

    def call(self, op, expected="ok", *, reason=None, session=None, label=None, missing=False, display=None, **fields):
        row = {"op": op, **fields}
        if op != "hello":
            row["session"] = session or self.control
        if label is not None:
            row["as"] = label
        self.wire = None
        reply = self.client.command(row)
        event = dict(request=row, wire=self.wire, reply=reply, image=None, sources=None)
        self.events += 1
        if missing:
            event["missingMap"] = True
        if display is not None:
            self.views[str(self.events)] = display
        try:
            require(reply["result"] == expected and (reason is None or reply["reason"] == reason),
                    f"{self.events} {op}: expected {expected}/{reason}, got {reply['result']}/{reply['reason']}")
            if reply["current"] is not None:
                current = reply["current"]
                require(identity(current, self.before) or (not self.first and identity(current, self.after)),
                        "unexpected delivery")
                self.first = False
            if expected == "ok":
                if op == "region":
                    event["sources"] = self.client.sources(reply)
                elif op == "image":
                    dest = self.out / f"image-{self.events:04d}.png"
                    self.client.save_image(reply, fields["frame"], dest)
                    event["image"] = dest.name
                    self.images += 1
                elif op == "step":
                    if label is not None:
                        names = label if isinstance(label, list) else [label]
                        self.frames.update(zip(names, reply["frames"], strict=True))
                    measured = int(reply["elapsedNs"] or 0)
                    require(measured > 0, "no application timing")
                    self.steps.setdefault(fields["capture"], []).append(measured)
        finally:
            self.log.write(json.dumps(event, ensure_ascii=True, separators=(",", ":"), allow_nan=False) + "\n")
            self.log.flush()
        self.last = event
        return reply

    def hello(self, name, role="control", expected="ok", **kwargs):
        return self.call("hello", expected, label=name, role=role, **kwargs)

    def pause(self):
        response = self.call("pause")
        require(response["state"] == "paused" and int(response["games"]) >= 1, "no live game before pause")
        count = response["games"]
        require(self.call("query", session="r")["games"] == count, "pause advanced game")
        return response

    def step(self, label=None, mode="plain", capture="pixels", expected="ok"):
        before = self.last["reply"]
        count = int(before["games"])
        response = self.call("step", expected, label=label, mode=mode, capture=capture)
        report = response["report"]
        require(response["state"] == "paused" and int(response["games"]) == count + 1 and
                report["entered"] and report["closed"] and report["frame"] == response["lastFrame"] and
                int(report["frame"]) == int(before["lastFrame"]) + 1, "wrong game step")
        if expected != "ok":
            require(not report["submitted"] and report["firstError"] and not response["frames"],
                    "partial capture on failed submission")
            return response
        require(report["submitted"] and not report["firstError"], "submission failed")
        frames = response["frames"]
        count = 0 if capture == "off" else 2 if mode == "double" else 1
        require(len(frames) == count, "unexpected number of submissions")
        for i, frame in enumerate(frames):
            rows = 4 if mode == "overlay" or i else 2
            state = {"records": "not_requested", "pixels": "ready", "delay": "pending"}[capture]
            require(frame["records"] == rows and frame["frame"] == report["frame"] and
                    frame["presented"] and frame["readback"] == state and
                    (frame["width"], frame["height"]) == (64, 32), "bad submission")
        if count == 2:
            require(int(frames[1]["submission"]) == int(frames[0]["submission"]) + 1, "merged submissions")
        return response

    def image(self, name, mode="plain"):
        reply = self.call("image", frame=name, session="r")
        data = bytes.fromhex(reply["rgba"])

        def pixel(x, y):
            i = (y * 64 + x) * 4
            return tuple(data[i:i+4])

        x = 32 if mode == "shift" else 0
        red = {"pressed": 47, "overlay": 95}.get(mode, 255)
        sample = pixel(x + 8, 8)
        require(abs(sample[0] - red) <= (red != 255) and sample[1:] == (0, 0, 255) and
                pixel(x + 24, 8) == (255, 0, 0, 255), "unexpected sample")
        if x:
            require(pixel(8, 8) == (0, 0, 0, 255), "old viewport still occupied")
        return reply

    def region(self, name, kinds=("scene",), *, x=8, y=8, moved=False, missing=False, **options):
        reply = self.call("region", session="r", frame=name, x=x, y=y, width=1, height=1,
                          missing=missing, **options)
        require(tuple(r["kind"] for r in reply["records"]) == kinds, "wrong region or painter order")
        for record, source in zip(reply["records"], self.last["sources"], strict=True):
            if missing:
                require(source["status"] == "missing" and source["reason"] == "map_missing" and
                        source["texture"] is None and not source["candidates"], "borrowed another map")
                continue
            path = "art/weapons/b.png" if moved else "art/blade.png"
            require(source["texture"]["path"] == path and source["texture"]["localId"] == "7", "wrong slice")
            if record["kind"] == "scene":
                require(source["status"] == "resolved" and len(source["candidates"]) == 1 and
                        record["localId"] == "11" and record["field"] == "1" and record["component"],
                        "unresolved scene field")
            else:
                require(record["component"] is None and record["origin"] is None and not source["candidates"],
                        "invented a scene owner")
        return reply

    def ready(self):
        before = self.last["reply"]
        for _ in range(100):
            reply = self.call("pump")
            require(reply["games"] == before["games"] and reply["current"] == before["current"],
                    "technical pump published a change")
            phase = reply["change"]["phase"]
            if phase == "ready":
                return
            require(phase in ("directory", "startup", "on_demand", "uploading"), f"bad transition: {phase}")
        raise RuntimeError("candidate did not reach ready")

    def permissions(self):
        self.hello("badProtocol", expected="incompatible", protocol=1, reason="protocol")
        self.hello("badRun", expected="expired", run=changed(self.client.run), reason="run")
        self.hello("r", "read")
        self.call("query", session="r")
        self.call("pause", "denied", session="r", reason="read_only")
        first = self.hello("c")
        self.hello("duplicate", expected="conflict", reason="controller")
        for i in range(6):
            self.hello(f"slot{i}", "read")
        self.hello("full", "read", "unavailable", reason="sessions")
        for i in range(6):
            self.call("detach", session=f"slot{i}")
        self.call("query", "expired", session="slot0", reason="session")
        self.call("step", "conflict", mode="plain", capture="pixels", reason="not_paused")
        self.pause()
        self.call("resume", "expired", generation=first["generation"] + 1, reason="runtime")
        self.call("resume", "expired", run=changed(self.client.run), reason="run")
        self.call("resume", "incompatible", buildId=changed(self.before["buildId"]), reason="build")
        self.call("resume", "expired", contentRevision=changed(self.before["contentRevision"]), reason="catalog")
        self.call("resume", "expired", mount=2, reason="catalog")
        self.call("move", "denied", session="r", reason="read_only", **self.move)
        for key in self.move:
            self.call("move", "incompatible", **{**self.move, key: changed(self.move[key])})
        check = self.call("query")
        require(check["state"] == "paused" and check["change"]["phase"] == "none", "unauthorized execution")

    def focus(self):
        focus = self.last["reply"]["focus"]
        press = dict(kind="press", code=1)
        ticket = self.call("inject", focus=focus, **press)["input"][0]
        lost = self.call("focus", value=0)
        require(not lost["focused"] and lost["pressed"] == lost["captured"] == "0" and
                lost["input"] == [{**ticket, "result": "cancelled"}], "input survived focus loss")
        self.call("inject", "unavailable", focus=lost["focus"], **press)
        self.call("focus", value=1)
        self.call("inject", "expired", focus=focus, **press)
        suspended = self.call("suspend", value=1)
        self.call("inject", "unavailable", focus=suspended["focus"], reason="suspended", **press)
        self.call("resume", "unavailable", reason="suspended")
        self.call("step", "unavailable", mode="plain", capture="off", reason="suspended")
        resumed = self.call("suspend", value=0)
        require(resumed["games"] == lost["games"] and not resumed["focused"], "suspension opened a frame")
        self.call("focus", value=1)

    def capture(self):
        initial = self.step("old")
        require(not initial["input"], "cancelled edge reached game")
        repeat = self.call("step", "expired", seq=initial["seq"], mode="plain", capture="pixels",
                           label="old", reason="sequence")
        again = self.call("step", "expired", seq=initial["seq"], mode="overlay", capture="off", reason="sequence")
        require(initial["games"] == repeat["games"] == again["games"], "replayed a step")
        old = self.image("old")
        self.region("old", missing=True)
        self.client.register(self.before)
        left = self.region("old")
        right = self.region("old", x=24)
        require(left["records"][0]["component"]["world"] != right["records"][0]["component"]["world"],
                "two Worlds collapsed")
        self.region("old", x=16)
        self.region("old", (), x=32)
        expected = {**self.frames["old"], **{k: old[k] for k in ("run", "id", "generation", "session", "seq")}}
        transform = dict(x=15, y=-5, numerator=3, denominator=2)
        view = trace_images.ScreenshotView(old, expected, **transform)
        self.step("shift", "shift")
        self.region("shift", ())
        self.region("shift", x=40)
        self.image("shift", "shift")
        selection = (27, 7, 1, 1)
        area = view.region(*selection)
        require([area[k] for k in ("x", "y", "width", "height")] == [8, 8, 1, 1], "bad scaled selection")
        resolved = self.call("region", session="r", display={**transform, "selection": selection}, **area)
        require(resolved["records"] == left["records"], "used the current viewport")
        for key in (*nova_trace.TICKET, *nova_trace.DIGESTS, "mount"):
            frame = dict(self.frames["old"])
            frame[key] = changed(frame[key]) if key in nova_trace.DIGESTS else str(int(frame[key]) + 17)
            self.call("image", "expired", frame=frame, reason="history")
        self.call("region", "invalid", frame="old", x=63, y=0, width=2, height=1, reason="region")
        require(self.image("old")["rgba"] == old["rgba"], "historical image changed")

    def layers(self):
        focus = self.last["reply"]["focus"]
        for code in (1, 2):
            self.call("inject", focus=focus, code=code, kind="press")
        pressed = self.step("pressed", "overlay")
        require([i["result"] for i in pressed["input"]] == ["ui", "game"], "wrong consumer")
        self.image("pressed", "pressed")
        for code in (1, 2):
            self.call("inject", focus=focus, code=code, kind="release")
        released = self.step("layers", "overlay")
        require(released["pressed"] == "0" and len(released["input"]) == 2, "release not consumed")
        self.image("layers", "overlay")
        kinds = ("scene", "direct", "ui")
        all_hits = self.region("layers", kinds)["records"]
        require([r["tag"] for r in all_hits] == ["0", "101", "102"], "unknown owner order")
        self.region("layers", ("scene", "direct"), x=3)
        self.region("layers", ("scene", "direct"), x=12)
        self.region("layers", ("scene",), x=14)
        page, start = [], 0
        for _ in range(5):
            part = self.call("region", frame="layers", x=8, y=8, width=1, height=1, first=start, limit=1)
            page.extend(part["records"])
            if not part["truncated"]:
                break
            require(part["next"] > start, "pagination stalled")
            start = part["next"]
        require(page == all_hits and not part["truncated"], "lost records across pages")
        self.step("records", capture="records")
        self.region("records")
        self.call("image", "unavailable", frame="records", reason="not_requested")
        self.step(capture="off")
        self.step(mode="fail", expected="unavailable")
        self.step(["lateA", "lateB"], mode="double", capture="delay")
        self.call("image", "pending", frame="lateA", reason="readback")
        self.call("image", "pending", frame="lateB", reason="readback")
        self.call("step", "conflict", mode="plain", capture="delay")
        self.step("overwrite", "shift")
        self.image("overwrite", "shift")
        self.call("pump")
        self.image("lateA")
        self.image("lateB", "overlay")
        self.region("lateA")
        self.region("lateB", kinds)
        self.step("ninth")
        self.call("image", "expired", frame="old", reason="history")
        self.image("ninth")

    def handoff(self):
        self.step("pending", capture="delay")
        self.call("image", "pending", frame="pending", reason="readback")
        self.call("detach")
        self.call("image", "unavailable", session="r", frame="pending", reason="history")
        self.control = "temporary"
        self.hello(self.control)
        self.pause()
        self.call("pump")
        self.call("image", "expired", frame="pending", reason="history")
        self.step("drop")
        self.call("move", **self.move)
        self.ready()
        self.call("move", "conflict", **self.move)
        focus = self.last["reply"]["focus"]
        self.call("inject", focus=focus, code=2, kind="press")
        detached = self.call("detach")
        require(detached["change"]["phase"] == "cancelled" and detached["input"][0]["result"] == "cancelled" and
                not int(detached["pressed"]), "lost ownership left pending work")
        self.call("query", "expired", reason="session")
        self.call("image", "unavailable", session="r", frame="drop", reason="history")
        self.control = "c2"
        second = self.hello(self.control)
        require(identity(second["current"], self.before), "detached change published")
        self.pause()
        self.call("image", "expired", frame="drop", reason="history")
        self.call("pump")
        self.step("before")
        self.region("before")
        self.image("before")
        request = self.call("move", **self.move)
        self.call("move", "expired", seq=request["seq"], reason="sequence", **self.move)
        self.ready()
        switched = self.step("after")
        c = switched["change"]
        require(c["phase"] == "published" and c["effective"] == switched["lastFrame"] and
                c["before"] == self.frames["before"]["mount"] and c["after"] == self.frames["after"]["mount"] and
                int(c["after"]) == int(c["before"]) + 1 and identity(switched["current"], self.after),
                "switch did not publish at this begin")
        self.call("resume", "expired", reason="catalog", mount=c["before"])
        self.call("move", "conflict", **self.move)
        self.region("after", moved=True)
        self.region("after", x=24, moved=True)
        self.region("before")
        self.region("before", x=24)
        require(self.image("after")["rgba"] == self.image("before")["rgba"], "a source move changed pixels")
        resumed = self.call("resume")
        paused = self.pause()
        require(int(paused["games"]) > int(resumed["games"]), "resume did not run the game")
        self.step("postResume", mode="overlay")
        self.region("postResume", ("scene", "direct", "ui"), moved=True)
        self.image("postResume", "overlay")

    def loss(self):
        self.client.register(self.before)
        self.hello("r", "read")
        self.hello("c")
        self.pause()
        self.step("saved")
        before = self.image("saved")
        fault = self.step(["lostA", "lostB"], mode="double", capture="delay")
        for name in ("lostA", "lostB"):
            lost = self.call("image", "unavailable", frame=name, reason="lost")
            require(lost["games"] == fault["games"] and lost["frames"][0]["readback"] == "lost",
                    "recovery ran game or changed image")
        self.region("lostB", ("scene", "direct", "ui"))
        self.call("pump", "conflict", reason="execute")
        self.call("pump")
        self.step("new", mode="overlay")
        require(int(self.frames["new"]["device"]) > int(self.frames["lostB"]["device"]), "device unchanged")
        self.image("new", "overlay")
        self.region("new", ("scene", "direct", "ui"))
        self.call("image", "unavailable", frame="lostA", reason="lost")
        require(self.image("saved")["rgba"] == before["rgba"], "completed image lost during recovery")

    def stop(self):
        self.call("detach", session="r")
        self.call("inject", focus=self.last["reply"]["focus"], code=2, kind="press")
        stop = self.call("stop")
        require(stop["state"] == "stopping" and not stop["focused"] and
                [i["result"] for i in stop["input"]] == ["cancelled"], "incomplete stop")

    def run(self, profile):
        if profile == "fault":
            self.loss()
        elif profile == "dev":
            self.permissions()
            self.focus()
            self.capture()
            self.layers()
            self.handoff()
        else:
            raise ValueError(profile)
        self.stop()
        return {"commands": self.events, "images": self.images, "views": self.views,
                "roundTrip": timing(self.rtt), "roundTripNs": self.rtt,
                "step": {k: timing(v) for k, v in self.steps.items()}, "stepNs": self.steps}


def exercise(game, profile, run, target, data, out):
    with (out / "events.jsonl").open("x", encoding="utf-8", newline="\n") as stream:
        return Driver(game.exchange, run, target, data, out, stream).run(profile)
