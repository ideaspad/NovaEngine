"""Independent inputs and checks for the A application's unrestricted relaunch."""
from dataclasses import dataclass, field
import math
import struct

SIZES = [(1080, 1800), (1080, 2400), (720, 1600), (768, 1024), (393, 853)]


def plan():
    steps = []
    for index, (width, height) in enumerate(SIZES):
        stamp = 1 + 2 * index
        a, b, new = (1, stamp, 10 * stamp + 1), (2, stamp, 10 * stamp + 2), (1, stamp + 1, 10 * stamp + 3)
        frames, clocks = {}, {}

        def send(owner, label, action="frame", gesture="idle", dt=0, *, left=False, present=True, repeat=False):
            slot, generation, registration = owner
            frame = 0
            if action in ("frame", "blur", "redraw"):
                frame = frames.get(owner, 0) + int(not repeat)
                if owner not in (a, b, new):
                    frame += 1000  # A fresh frame ID cannot mask a registration mismatch.
                frames[owner] = frame
            clocks[owner] = clocks.get(owner, 0) + (0 if action == "redraw" else dt)
            steps.append(dict(name=f"{width}x{height}/{label}", action=action, id=slot, generation=generation,
                              registration=registration, frame=frame, now=clocks[owner], elapsed=dt, width=width,
                              height=height, gesture=gesture, x=width // 4 if left else width * 3 // 4,
                              y=int(height * .85), present=present))

        send(a, "a-start", "start")
        send(b, "b-start", "start")
        send(a, "duplicate", "start")
        send(a, "a-ground")
        send(b, "b-ground")
        send(a, "repeat-frame", gesture="tap", repeat=True)
        send(a, "launch-down", gesture="down")
        send(a, "launch", gesture="up", dt=2_000_000_000)
        send(a, "midair-language", gesture="tap", dt=25_000_000, left=True)
        send(b, "b-unchanged")
        send(a, "land-down", gesture="down", dt=25_000_000)
        send(a, "land-hold", gesture="held", dt=5_000_000)
        send(a, "lose-focus", "blur")
        send(a, "sleep", "suspend")
        send(a, "asleep", "wait", dt=8_000_000_000)
        send(b, "b-time", dt=75_000_000)
        send(b, "b-down", gesture="down")
        send(a, "wake", "resume")
        # Pass the full wall gap on the first S3 frame. Do not confirm that picture.
        send(a, "missed-display", "redraw", dt=8_000_000_000, present=False)
        send(a, "confirmed", "redraw")
        send(a, "old-release", gesture="up")
        send(a, "valid-time", dt=10_000_000)
        for tick in range(240):
            send(a, f"steady-{tick}", dt=8_333_333 + int(tick % 3 == 2))
        send(a, "fresh-down", gesture="down")
        send(a, "landing-request", gesture="up")
        send(a, "descent-language", gesture="tap", dt=100_000_000, left=True)
        for tick in range(3):
            send(a, f"descent-{tick}", dt=100_000_000)
        send(a, "touchdown", dt=16_700_000)
        send(a, "relaunch", gesture="tap")
        send(a, "lift-again", dt=100_000_000)
        send(a, "land-again", gesture="tap")
        send(a, "landed-again", dt=125_000_000)
        send(a, "fade", dt=125_000_000)
        send(a, "last-fade", dt=125_000_000)
        send(a, "drained", dt=125_000_000)
        send(a, "third-launch", gesture="tap", dt=100_000_000)
        send(a, "stop-held", gesture="down")
        send(a, "a-stop", "stop")
        send(new, "reopen", "start")
        send(new, "fresh-ground")
        send(a, "old-input", gesture="tap", dt=50_000_000)
        send((1, stamp, new[2]), "old-generation", gesture="tap")
        send((1, new[1], a[2]), "old-registration", gesture="tap")
        send((1, b[1], b[2]), "wrong-slot", gesture="tap")
        send(a, "late-ticket", "deliver")
        send(a, "late-stop", "stop")
        send(new, "current-ticket", "deliver")
        send(new, "release-after-reopen", gesture="up")
        send(b, "b-still-held", gesture="held")
        send(b, "b-launch", gesture="up", dt=100_000_000)
        send(new, "a-isolated")
        send(new, "new-language", gesture="tap", left=True)
        send(b, "b-more", dt=100_000_000)
        send(new, "new-launch", gesture="tap", dt=20_000_000)
        send(b, "b-stop", "stop")
        send(new, "a-survives", dt=20_000_000)
        send(new, "final-stop", "stop")
        send(new, "repeat-stop", "stop")
    return steps


def require(value, reason):
    if not value:
        raise ValueError(reason)


def number(word):
    return struct.unpack("<f", struct.pack("<I", word))[0]


def sprites(row):
    words = row["rows"]
    require(len(words) % 10 == 0, "truncated sprite")
    return {words[i + 7]: words[i:i + 10] for i in range(0, len(words), 10)}


STALE = {"repeat-frame", "old-input", "old-generation", "old-registration", "wrong-slot",
         "late-ticket", "late-stop", "repeat-stop"}
LANGUAGE = {"midair-language", "descent-language", "new-language"}
THRUST = {"launch", "landing-request", "relaunch", "land-again", "third-launch", "b-launch", "new-launch"}
HELD = {"launch-down", "land-down", "land-hold", "fresh-down", "stop-held", "b-down", "b-still-held"}


def f32(value):
    return struct.unpack("<f", struct.pack("<f", value))[0]


@dataclass
class Flight:
    """Reference driven solely by the scripted actions and the contract's elapsed-time cap."""
    chinese: bool = False
    launched: bool = False
    height: float = 0
    ns: int = 0
    seconds: float = 0
    steps: int = 0
    launch_ns: int = 0
    requested: int = 0
    dropped: int = 0
    births: list = field(default_factory=list)
    shown: int = 0
    target: int = 1
    instance: int = 0

    def tick(self, label, elapsed):
        if label in LANGUAGE:
            self.chinese = not self.chinese
        if label in THRUST:
            self.launched = not self.launched
        dt = min(elapsed, 125_000_000)
        self.ns += dt
        self.steps += int(dt != 0)
        self.height = min(1, max(0, self.height + (1 if self.launched else -1) * dt * 2.4e-9))
        # Particle age uses the SDK's Float32 deltas, unlike the integer birth budget.
        # At nominal 440 ms the first cohort can remain transparent for one more tick.
        self.seconds += f32(f32(dt) * f32(1e-9))
        self.births = [t for t in self.births if self.seconds - t < f32(.44)]
        if self.launched:
            self.launch_ns += dt
            due = self.launch_ns * 92 // 1_000_000_000
            delta = due - self.requested
            accepted = min(48 - len(self.births), delta)
            self.births.extend([self.seconds] * accepted)
            self.requested = due
            self.dropped += delta - accepted

    def plume(self):
        return dict(steps=self.steps, elapsedNs=self.ns, requested=self.requested,
                    emitted=self.requested - self.dropped, live=len(self.births), dropped=self.dropped, capacity=48)


def check_draw(record, state, label, report):
    step = record["step"]
    width, height = step["width"], step["height"]
    scale = min(width / 1080, height / 1800)
    sprites_by_tag = sprites(record)
    count = len(state.births)
    order = [1, 2, 3, *range(100, 100 + count), 5, 4, 7, 9, 11]
    require(record["rows"][7::10] == order, "draw order or plume count")
    textures = [1, 2, 3, *([6] * count), 5, 4, 7 + state.chinese, 9 + state.chinese,
                11 + 2 * state.chinese + state.launched]
    require(record["rows"][8::10] == textures, "title or action texture")
    for tag, row in sprites_by_tag.items():
        require(row[9] == (tag if tag in (2, 3, 4) else 0), "object identity")
        require(row[1] == row[3] == 0 and number(row[0]) > 0 and number(row[4]) > 0, "invalid transform")
    ship = sprites_by_tag[4]
    y = number(ship[5]) + number(ship[4]) / 2
    lift = state.height ** 2 * (3 - 2 * state.height)
    expected = height * (.51 - .2 * lift) + scale * 6 * math.sin(3 * state.ns / 1e9)
    require(abs(y - expected) < .01, "flight height")
    nozzle = number(sprites_by_tag[5][5])
    require(abs(nozzle - y - 111 * scale) < .01, "nozzle")
    for tag, middle in ((9, width / 4), (11, 3 * width / 4)):
        box = sprites_by_tag[tag]
        require(abs(number(box[0]) - 378 * scale) < .001 and abs(number(box[4]) - 152 * scale) < .001
                and abs(number(box[2]) + number(box[0]) / 2 - middle) < .001
                and abs(number(box[5]) + number(box[4]) / 2 - height * .85) < .001, "button geometry")
    left = right = 0
    for i, birth in enumerate(state.births):
        p = sprites_by_tag[100 + i]
        elapsed = (state.seconds - birth) / f32(.44)
        require(p[0] == p[4] and abs(number(p[0]) / scale - (28 - 19 * elapsed)) < .001, "particle size or age")
        alpha = p[6] & 255
        require(abs(alpha - 255 * (1 - elapsed)) <= .51, "particle fade")
        if alpha >= 64:
            require(number(p[5]) > nozzle, "exhaust above nozzle")
            dx = (number(p[2]) + number(p[0]) / 2 - width / 2) / scale
            left += int(dx < -14)
            right += int(dx > 14)
    if label.startswith("steady-") and int(label.split("-")[1]) >= 120:
        require(min(left, right) >= 3, "120Hz plume side coverage")
        report["minLeft"] = min(report["minLeft"], left)
        report["minRight"] = min(report["minRight"], right)
        report["steadyFrames"] += 1
    if label == "steady-239":
        report["afterLargeStep"] = state.plume()
    if label in ("midair-language", "confirmed", "landing-request", "descent-language", "touchdown", "relaunch",
                 "lift-again", "drained", "b-launch", "fresh-ground", "a-survives"):
        report["observations"][label] = dict(frame=step["frame"], session=step["id"], centerY=y, live=count,
                                             title=sprites_by_tag[7][8], action=sprites_by_tag[11][8])


def verify(trace, mode, revision, script=None):
    events = script or plan()
    require(len(trace) == len(events), "missing events")
    reports, active, retired = {}, {}, set()
    instances = set()
    frames = stale = 0
    held_picture = None
    for row, step in zip(trace, events, strict=True):
        name = step["name"]
        size, label = name.split("/")
        dimension = reports.setdefault(size, {"minLeft": 48, "minRight": 48, "steadyFrames": 0, "observations": {}})
        action, slot = step["action"], step["id"]
        owner = slot, step["generation"], step["registration"]
        try:
            require(row["step"] == step, "wrong input")
            expected = ("Stale" if label in STALE else "Conflict" if label == "duplicate" else
                        "Unsupported" if label == "current-ticket" else "Ok")
            require(row["status"] == expected, "registration status")
            stale += int(expected == "Stale")
            draw = action in ("frame", "blur", "redraw") and expected == "Ok"
            require(row["inputCalls"] == row["drawCalls"] == int(draw) and bool(row["rows"]) == draw, "I/O count")
            elapsed = 0 if mode == "base" and action == "redraw" else step["elapsed"]
            require(row["elapsed"] == elapsed, "wrong clock")
            if expected == "Ok":
                if action == "start":
                    require(owner not in active, "reused live owner")
                    active[owner] = Flight()
                if action == "stop":
                    del active[owner]
                    retired.add(slot)
            state = active.get(owner)
            if state and action == "suspend":
                state.shown = 0
            if state and action == "resume":
                state.target += 1
            if draw:
                frames += 1
                state.tick(label, 0 if action == "redraw" else step["elapsed"])
                check_draw(row, state, label, dimension)
                if label == "land-hold":
                    held_picture = row["rows"]
                if label in ("lose-focus", "missed-display", "confirmed", "old-release"):
                    require(row["rows"] == held_picture, "simulation changed before fresh time")
            if mode != "base":
                old_display = "Stale" if draw and slot in retired else None
                require(row["ticket"] == old_display, "old display ticket")
                receipt = ("Ok" if step["present"] else "NotPresented") if draw else None
                require(row["receipt"] == receipt, "presentation result")
                view = row["observed"]
                require(bool(view) == bool(state), "stale ownership")
                if draw:
                    retired.discard(slot)
                    require(view["inputVersion"] == state.shown, "input used unconfirmed layout")
                    if step["present"]:
                        state.shown = step["frame"]
                    click = 1 if label in LANGUAGE else 2 if label in THRUST else 0
                    require(view["clicked"] == click and view["holding"] == (2 if label in HELD else 0), "capture")
                    require(view["activeRevision"] == revision, "wrong project binding")
                if state:
                    if not state.instance:
                        require(view["instanceId"] > 0 and view["instanceId"] not in instances, "instance reused")
                        state.instance = view["instanceId"]
                        instances.add(state.instance)
                    require(view["instanceId"] == state.instance and view["target"] == slot
                            and view["worldId"] == owner[2], "wrong instance or world")
                    require(view["presentedVersion"] == state.shown and view["targetGeneration"] == state.target,
                            "stale target or premature publication")
                    require(view["chinese"] == state.chinese and view["launched"] == state.launched, "game state")
                    require(abs(view["height"] - state.height) < .00001
                            and abs(view["time"] - state.ns / 1e9) < .00001, "simulation clock or height")
                    require(view["plume"] == state.plume(), "particle counters")
            else:
                require(row["observed"] is row["receipt"] is row["ticket"] is None, "view state in original")
        except (ValueError, KeyError, TypeError) as error:
            raise ValueError(f"{name}: {error}") from error
    require(not active and all(r["steadyFrames"] == 120 for r in reports.values()), "missing session or steady run")
    return dict(frames=frames, events=len(trace), stale=stale, observations=reports,
                viewInstances=len(instances), revision=revision)


def reject_mutations(trace, mode, revision):
    """A changed receipt, blocked input or sprite must produce a localized replay failure."""
    failures = {}
    script = plan()
    rows = list(trace)

    def challenge(label, **changes):
        index = next(i for i, step in enumerate(script) if step["name"].endswith("/" + label))
        rows[index] = dict(trace[index], **changes)
        try:
            verify(rows, mode, revision, script)
        except ValueError as error:
            require(str(error).startswith(script[index]["name"]), f"wrong rejection for {label}")
            failures[label] = str(error)
        else:
            raise ValueError(f"Checker accepted changed {label}")
        finally:
            rows[index] = trace[index]

    def original(label):
        return next(row for row in trace if row["step"]["name"].endswith("/" + label))

    challenge("old-input", inputCalls=1)
    challenge("late-stop", status="Ok")
    def replace_sprite(label, tag, offset, value):
        words = original(label)["rows"].copy()
        words[words[7::10].index(tag) * 10 + offset] = value
        challenge(label, rows=words)

    replace_sprite("b-unchanged", 7, 8, 8)
    challenge("missed-display", rows=original("valid-time")["rows"])
    replace_sprite("old-release", 11, 8, 13)
    replace_sprite("touchdown", 4, 5, sprites(original("descent-0"))[4][5])
    challenge("relaunch", rows=original("touchdown")["rows"])
    particle = original("steady-239")["rows"].copy()
    particle[3 * 10 + 6] ^= 255
    challenge("steady-239", rows=particle)
    if mode != "base":
        challenge("fresh-ground", ticket="Ok")
        challenge("lose-focus", observed=dict(original("lose-focus")["observed"], holding=2))
        advanced = original("valid-time")["observed"]["plume"]
        challenge("asleep", observed=dict(original("asleep")["observed"], plume=advanced))
        challenge("confirmed", observed=dict(original("confirmed")["observed"], presentedVersion=0))
        challenge("b-more", observed=dict(original("b-more")["observed"], activeRevision=""))
    return failures


def compare(baseline, view):
    """All command words, including both buttons, must match the unchanged project."""
    frames = 0
    for a, b in zip(baseline, view, strict=True):
        name = a["step"]["name"]
        require(a["status"] == b["status"], f"{name}: callback difference")
        frames += a["drawCalls"]
        if a["rows"] != b["rows"]:
            pairs = zip(a["rows"], b["rows"])
            first = next((i for i, (x, y) in enumerate(pairs) if x != y), "length")
            raise ValueError(f"{name}: first differing draw word {first}")
    return dict(matchingSceneFrames=frames, identicalCommands=True)
