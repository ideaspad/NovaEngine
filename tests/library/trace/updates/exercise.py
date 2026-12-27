"""Drive approved development changes on one running external game per scenario."""

import hashlib
import json
from pathlib import Path
import sys
import time


QA = Path(__file__).resolve().parents[4] / "tools/qa_cli"
sys.path.insert(0, str(QA))
try:
    import nova_trace
    import trace_assignments
    import trace_catalog
    import trace_sources
    import trace_suggestions
finally:
    del sys.path[0]

SCENARIOS = {
    "devAB": ("dev", "AB"), "devPQ": ("dev", "PQ"),
    "faultAB": ("fault", "AB"), "faultPQ": ("fault", "PQ"),
    "readOnly": ("dev", "AB"), "ship": ("ship", "A"),
}
IDENTITY = (
    "store world worldGen collection collectionGen entity entityGen type component componentGen "
    "revision localId field root asset node siteCount site lease guid slice variant"
).split()


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def changed(pin):
    return ("2" if pin[0] == "1" else "1") + pin[1:]


def plans(data, target):
    # Only the application and its controller can approve a change.
    result = {}
    for transition in ("A->B", "B->A", "P->Q"):
        paths = []
        for key in (transition[0], transition[-1]):
            paths.extend((data / "projects" / key, data / "out/d" / target / key))
        proposal = trace_suggestions.suggest(*paths, target=target, transition=transition)
        result[transition] = trace_suggestions.verify(proposal, *paths, target=target, transition=transition)
    return result


class Trial:
    def __init__(self, game, run, target, data, out, log, case, proposals):
        self.host = game
        self.client = nova_trace.Client(self.exchange, run=run, target=target)
        self.profile, self.branch = SCENARIOS[case]
        self.out, self.log, self.proposals = out, log, proposals
        self.catalogs = {}
        for letter in self.branch:
            catalog = trace_catalog.load(data / "out/d" / target / letter, target=target)
            self.client.register(catalog)
            self.catalogs[catalog["delivery"]] = catalog
        self.controller = "c"
        self.events = self.images = self.published = 0
        self.wire = self.last = None
        self.times = []

    def exchange(self, line):
        require(self.wire is None, "unexpected retry")
        self.wire = line
        start = time.perf_counter_ns()
        response = self.host.exchange(line)
        self.times.append(time.perf_counter_ns() - start)
        return response

    def catalog(self, version):
        stage = self.catalogs[version["delivery"]]
        require(all(stage[name] == version[name] for name in nova_trace.DIGESTS), "unexpected active version")
        return stage

    def call(self, op, expected="ok", *, reason=None, session=None, polling=False, **fields):
        request = dict(op=op, **fields)
        if op != "hello":
            request["session"] = session or self.controller
        self.wire = None
        reply = self.client.command(request)
        self.events += 1
        row = dict(request=request, wire=self.wire, reply=reply, roundTripNs=self.times[-1])
        if polling:
            row["polling"] = True
        try:
            require(reply["result"] == expected and (reason is None or reply["reason"] == reason),
                    f"{self.events} {op} expected {expected}/{reason}, got {reply['result']}/{reply['reason']}")
            current = reply["current"]
            if current is not None:
                row["live"] = trace_assignments.resolve_live(current, reply["project"], self.catalog(current))
                require(row["live"]["status"] == "resolved", "unresolved live assignment")
                self.last = reply
            if expected == "ok" and op == "image":
                file = self.out / f"image-{self.events:04d}.png"
                row["metadata"] = self.client.save_image(reply, fields["frame"], file)
                row.update(image=file.name, sha256=digest(file))
                self.images += 1
            if expected == "ok" and op == "region":
                frame, = reply["frames"]
                catalog = self.catalog(frame)
                # A shared texture does not give a tagged batch a scene owner.
                rows = [trace_assignments.resolve(frame, record, reply["project"], catalog)
                        if record["kind"] == "scene" else trace_sources.resolve(frame, record, catalog)
                        for record in reply["records"]]
                row["sources"] = rows
                require(not reply["truncated"] and all(item["status"] == "resolved" for item in rows),
                        "missing submission sources")
        finally:
            self.log.write(json.dumps(row, ensure_ascii=True, allow_nan=False, separators=(",", ":")) + "\n")
            self.log.flush()
        return reply

    def hello(self, label, role="control", expected="ok", **fields):
        return self.call("hello", expected, **{"as": label}, role=role, **fields)

    def project(self, text, expected="ok", *, reason=None, **fields):
        return self.call("project", expected, text=text, reason=reason, **fields)

    def command(self, transition):
        proposal = self.proposals[transition]
        before, after = proposal["before"], proposal["after"]
        require(all(self.last["current"][key] == before[key] for key in nova_trace.DIGESTS),
                "proposal does not describe this running game")
        words = ["publish", after["delivery"], after["sourceMap"], before["delivery"], before["sourceMap"]]
        live = self.last["project"]
        words.extend(live[key] for key in ("device", "generation", "write", "layer"))
        if self.branch == "PQ":
            words.extend(live[key] for key in IDENTITY)
        return " ".join(words)

    def wait(self, goal="ready"):
        # Normal host ticks maintain the store while paused. An explicit pump
        # also completes delayed readbacks, so reserve that for after the swap.
        old = self.last
        for _ in range(120):
            result = self.call("query", session="r", polling=True)
            require(result["games"] == old["games"] and result["current"] == old["current"],
                    "maintenance advanced the application")
            phase = result["change"]["phase"]
            if phase == goal:
                return result
            require(phase in ("directory", "startup", "on_demand", "uploading"), f"unexpected phase {phase}")
        raise RuntimeError("update did not settle")

    def fetch(self, label, *, overlay=False):
        image = self.call("image", session="r", frame=label)
        full = self.call("region", session="r", frame=label, x=0, y=0, width=32, height=16)
        frame, = image["frames"]
        records = full["records"]
        require(full["frames"] == image["frames"] and len(records) == frame["records"],
                "incomplete full-frame sources")
        if overlay:
            # The tagged draws cover the main sprite in AB and the edited preview in PQ.
            hit = 1 if self.branch == "PQ" else 0
            point = self.call("region", session="r", frame=label, x=8 + 16 * hit, y=8, width=1, height=1)
            require([(r["kind"], r["tag"]) for r in records] ==
                    [("scene", "0"), ("scene", "0"), ("direct", "101"), ("ui", "102")]
                    and records[2]["batch"] == records[3]["batch"] and records[2]["batch"]
                    and point["frames"] == image["frames"] and point["records"] == [records[hit], *records[2:]],
                    "wrong overlapping scene, batch or UI")

    def step(self, label=None, delay=False, *, overlay=False):
        old = self.last
        visible = int(old["project"]["visible"])
        require(bool(label) == bool(visible), "a visible step requires an archive label")
        fields = {"as": label} if visible else {}
        require(not overlay or (visible == 2 and not delay), "overlay requires both worlds and immediate readback")
        result = self.call("step", mode="overlay" if overlay else "plain",
                           capture="delay" if delay else "pixels" if visible else "off", **fields)
        report = result["report"]
        require(int(result["games"]) == int(old["games"]) + 1 and result["state"] == "paused" and
                report["entered"] and report["closed"] and not report["firstError"]
                and report["submitted"] == bool(visible) and len(result["frames"]) == int(bool(visible)),
                "unexpected game or submission count")
        if delay:
            self.call("image", "pending", session="r", frame=label, reason="readback")
        elif visible:
            self.fetch(label, overlay=overlay)
        return result

    def refuse_stale(self, text):
        current = self.last["current"]
        words = text.split()
        self.project(text, "denied", session="r", reason="read_only")
        self.project(text, "expired", generation=self.last["generation"] + 1, reason="runtime")
        self.project(text, "expired", run=changed(self.client.run), reason="run")
        self.project(text, "incompatible", buildId=changed(current["buildId"]), reason="build")
        self.project(text, "expired", contentRevision=changed(current["contentRevision"]), reason="catalog")
        self.project(text, "expired", mount=int(current["mount"]) + 1, reason="catalog")
        self.call("move", "conflict", delivery=words[1], sourceMap=words[2], reason="execute")
        # Each old-value guard must be checked independently, including the
        # identity and lease of the nested preview, even for identical values.
        for index in range(1, len(words)):
            stale = words.copy()
            stale[index] = changed(words[index]) if index <= 4 else str(int(words[index]) + 1)
            self.project(" ".join(stale), "incompatible" if index <= 2 else "expired", reason="project")
        self.project(text + " 0", "invalid", reason="project")
        self.project("fault", "invalid", reason="project")
        require(self.last["change"]["phase"] == "none" and self.last["project"]["owner"] == "0",
                "failed operation bound the application")

    def begin(self, transition):
        text = self.command(transition)
        ack = self.project(text)
        live = ack["project"]
        require(live["acceptedSession"] == ack["session"] and live["acceptedSeq"] == ack["seq"] and
                live["accepted"] == ack["change"]["serial"] != "0" and ack["change"]["phase"] == "directory",
                "missing acceptance receipt")
        return text

    def refused_at_frame(self, transition, action, label):
        old = self.last["current"]
        text = self.begin(transition)
        self.wait()
        self.project(action)
        result = self.step(label)
        # The frame boundary can put a failed final check back in Directory.
        # Observe the terminal conflict on a later maintenance tick.
        require(result["current"] == old and result["change"]["effective"] == "0"
                and result["change"]["phase"] in ("directory", "rejected"),
                "stale candidate won at publication")
        if self.last["change"]["phase"] != "rejected":
            self.wait("rejected")
        require(self.last["current"] == old and self.last["change"]["status"] == 7,
                "missing final conflict")
        if action == "edit":
            self.project("discard")
        else:
            self.project(text, "expired", reason="project")

    def handoff(self, transition):
        text = self.begin(transition)
        self.project(text, "expired", seq=self.last["seq"], reason="sequence")
        self.wait()
        self.project(text, "conflict", reason="project")
        ended = self.call("detach")
        require(ended["change"]["phase"] == "cancelled" and ended["project"]["owner"] == "0" and
                ended["state"] == "running", "handoff left an active request")
        self.project(text, "expired", reason="session")
        self.controller = "fresh"
        self.hello(self.controller)
        self.call("pause")

    def placements(self, transition):
        self.project("edit")
        self.project(self.command(transition), "conflict", reason="project")
        require(self.last["project"]["owner"] == "0", "conflict claimed the session")
        self.project("discard")
        self.refused_at_frame(transition, "edit", "editing")
        stale = self.command(transition)
        self.project("override")
        self.step("override")
        self.project(self.command(transition), "conflict", reason="project")
        self.project("clear")
        self.project(stale, "expired", reason="project")
        self.step("cleared")

    def fault(self, transition):
        old = self.last["current"]
        self.project("fault")
        self.begin(transition)
        failure = self.wait("rejected")
        live = failure["project"]
        guid = "c300000000000013" if self.branch == "PQ" else "c300000000000012"
        require(live["failedStage"] == "8" and int(live["failedGuid"]) == int(guid, 16)
                and not int(live["published"]), "last upload not rejected")
        require(self.step("retained")["current"] == old, "failed upload changed the game")

    def confirm(self, step, transition):
        live = step["project"]
        after = self.proposals[transition]["after"]
        self.published += 1
        require(live["prepared"] == live["accepted"] != "0" and live["published"] == step["lastFrame"] and
                step["change"]["phase"] == "published" and step["change"]["effective"] == step["lastFrame"] and
                int(step["current"]["mount"]) == 1 + self.published and
                all(step["current"][key] == after[key] for key in nova_trace.DIGESTS), "wrong publication")

    def delayed(self, transition):
        old = self.step("late", delay=True)
        self.begin(transition)
        self.wait()
        self.project("show main")
        self.call("resume", "conflict", reason="execute")
        main = self.step("main")
        self.confirm(main, transition)
        require(main["project"]["firstPreview"] == "0", "hidden preview reported use")
        self.project("show none")
        self.step()
        self.step()
        self.project("show both")
        shown = self.step("updated")
        require(shown["project"]["firstPreview"] == shown["lastFrame"]
                and int(shown["lastFrame"]) == int(main["lastFrame"]) + 3,
                "missing first use after hidden frames")
        self.call("image", "pending", session="r", frame="late", reason="readback")
        self.call("pump")
        self.fetch("late")
        require(self.last["frames"][0]["mount"] == old["current"]["mount"] != shown["current"]["mount"],
                "late pixels attributed to the new delivery")

    def apply(self, transition, label):
        self.begin(transition)
        self.wait()
        self.confirm(self.step(label), transition)

    def drive(self, case):
        transition = "->".join(self.branch)
        self.hello("r", "read")
        self.project(self.command(transition), "denied", session="r", reason="read_only")
        if case == "readOnly":
            self.hello("blocked", expected="denied", reason="control_disabled")
            self.call("pause", "denied", session="r", reason="read_only")
            self.call("stop", "denied", session="r", reason="read_only")
            self.call("query", session="r")
            self.call("detach", session="r")
            return
        self.hello(self.controller)
        self.project("show none", "conflict", reason="not_paused")
        first = self.call("pause")
        require(first["state"] == "paused" and int(first["games"]) > 0, "no running game")
        self.step("initial")
        self.step("initialOverlay", overlay=True)
        if self.profile == "fault":
            self.fault(transition)
            self.step("retainedOverlay", overlay=True)
            self.apply(transition, "recovered")
            self.step("recoveredOverlay", overlay=True)
            self.fetch("retainedOverlay", overlay=True)
        else:
            self.refuse_stale(self.command(transition))
            if self.branch == "AB":
                self.handoff(transition)
            else:
                self.placements(transition)
            self.refused_at_frame(transition, "revoke", "revoked")
            self.step("revokedOverlay", overlay=True)
            self.delayed(transition)
            self.step("updatedOverlay", overlay=True)
            self.fetch("revokedOverlay", overlay=True)
            if self.branch == "AB":
                self.apply("B->A", "restored")
                self.step("restoredOverlay", overlay=True)
                self.project(self.command(transition), "expired", mount=first["current"]["mount"], reason="catalog")
                self.fetch("updated")
                self.fetch("updatedOverlay", overlay=True)
        self.call("stop")


def exercise(game, run, target, data, out, case, proposals):
    events = out / "events.jsonl"
    with events.open("x", encoding="utf-8", newline="\n") as stream:
        trial = Trial(game, run, target, data, out, stream, case, proposals)
        trial.drive(case)
    return dict(commands=trial.events, images=trial.images, events=digest(events),
                published=trial.published, exchangesNs=sum(trial.times))
