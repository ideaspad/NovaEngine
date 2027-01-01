"""Independent nanosecond birth ledger and analytic trajectory checks for PLVIEW-04."""
from hashlib import sha256
import json
from math import cos, pi, sin
from pathlib import Path
import struct

from inspect_plume import meter, quads, require


SIZES = ((1080, 1800), (1080, 2400), (720, 1600), (768, 1024), (393, 853))
NS = 1_000_000_000


def f32(number):
    return struct.unpack("<f", struct.pack("<f", number))[0]


def inputs():
    for width, height in SIZES:
        def step(name, dt=0, button=0, *, pause=0, budget=-1, capacity=48):
            w, h = (width, height) if budget < 0 else (540, 900)
            x = round(w * button / 4) if button else -1
            return dict(session=f"{width}x{height}/{capacity}", name=name, width=w, height=h,
                        dtNs=dt, pauseNs=pause, tapX=x, tapY=round(h * .85), capacity=capacity, viewBudget=budget)

        yield step("ground")
        yield step("chinese", button=1)
        yield step("launch", button=3)
        for n in range(1, 241):
            yield step(f"flight-{n}", n * NS // 120 - (n - 1) * NS // 120)
            if n == 130:
                yield step("pause", pause=7 * NS)
                yield step("second-view", budget=128)
                yield step("occluded-view", budget=3)
                yield step("no-slots", budget=0)
                yield step("redraw")
            if n == 160:
                yield step("english", button=1)

        yield step("land", button=3)
        for n in range(1, 5):
            yield step(f"descend-{n}", 100_000_000)
        yield step("before-expiry", 39_000_000)
        yield step("after-expiry", 2_000_000)
        yield step("rise", 125_000_000, 3)
        yield step("reverse", 50_000_000, 3)
        yield step("ignite", 125_000_000, 3)
        yield step("clamped", 2 * NS)
        yield step("pressure", 125_000_000, 3, capacity=2)
        yield step("full", 125_000_000, capacity=2)
        yield step("stop", button=3, capacity=2)
        for n in range(1, 5):
            yield step(f"drain-{n}", 125_000_000, capacity=2)
        yield step("restart", 125_000_000, 3, capacity=2)


def spike_inputs():
    # PLLOOP-02 starts the engine with a large step. Replay the same active
    # deltas separately so this case cannot affect the 240 fixed-rate steps.
    deltas = [2 * NS, 25_000_000, 25_000_000, 5_000_000, 10_000_000]
    deltas.extend((i + 1) * NS // 120 - i * NS // 120 for i in range(240))
    return [dict(session="spike", name=f"spike-{i}", width=1080, height=1800, dtNs=dt,
                 pauseNs=8 * NS if i == 4 else 0, tapX={0: 810, 1: 270}.get(i, -1),
                 tapY=1530, capacity=48, viewBudget=-1) for i, dt in enumerate(deltas)]


def trajectory(spark, ordinal, age, x, nozzle, scale):
    # Angles are in unsigned turns. Skipped births still advance the cursor.
    turn = ((ordinal * 0x9e3779b9) & 0xffffffff) / 2**32
    angle = pi / 2 + (turn - .5) * 1.65
    expected_x = 260 * cos(angle) * age
    expected_y = 66 + (260 * sin(angle) + 80 + 55 * age) * age
    require(abs((spark.x + spark.w / 2 - x) / scale - expected_x) < .002
            and abs((spark.y + spark.h / 2 - nozzle) / scale - expected_y) < .002
            and abs(spark.w / scale - (28 - 19 * age / .44)) < .002, f"trajectory at birth {ordinal}")
    for i, (start, end) in enumerate(zip((255, 202, 120, 255), (255, 112, 25, 0))):
        actual = (spark.tint >> (24 - 8 * i)) & 255
        require(abs(actual - (start + (end - start) * age / .44)) < .51, f"fade at birth {ordinal}")


class Ledger:
    def __init__(self):
        self.enabled = self.chinese = False
        self.elapsed = self.active = self.steps = self.requested = self.emitted = 0
        self.pool_seconds = 0.
        self.lift = 0
        self.live = []
        self.flight = []
        self.peak = self.compared = self.flights = 0
        self.last_rows = None

    def check(self, item, sample):
        rows, w, h = sample["rows"], item["width"], item["height"]
        name, capacity, budget = item["name"], item["capacity"], item["viewBudget"]
        scale = min(w / 1080, h / 1800)
        if item["tapX"] >= 0:
            if item["tapX"] > w / 2:
                self.enabled = not self.enabled
            else:
                self.chinese = not self.chinese
        dt = min(item["dtNs"], 125_000_000)
        self.steps += dt > 0
        self.elapsed += dt
        self.lift = min(1, max(0, self.lift + (1 if self.enabled else -1) * dt * 2.4 / NS))
        # The emission cursor integrates integer ns. VfxPool.Update instead
        # receives float seconds and adds them to a double age. At exactly
        # 440 ms a fully faded spark can still occupy a slot for one step.
        self.pool_seconds += f32(f32(dt) * f32(1e-9))
        self.live = [spark for spark in self.live if self.pool_seconds - spark[2] < f32(.44)]
        if self.enabled:
            self.active += dt
        requested = 92 * self.active // NS
        accepted = min(requested - self.requested, capacity - len(self.live))
        self.live.extend((self.elapsed, self.requested + i + 1, self.pool_seconds) for i in range(accepted))
        self.emitted += accepted
        self.requested = requested
        self.peak = max(self.peak, len(self.live))
        require(sample["plume"] == dict(Steps=self.steps, ElapsedNs=self.elapsed, Requested=requested,
                Emitted=self.emitted, Dropped=requested - self.emitted, Live=len(self.live), Capacity=capacity),
                "emitter counters, capacity or elapsed time")
        if budget < 0:
            if capacity == 48:
                require(sample["original"] == sha256(struct.pack(f"<{len(rows)}I", *rows)).hexdigest(),
                        "command drift from unmodified Starport")
                self.compared += 1
            require(rows[-22] == (8 if self.chinese else 7)
                    and rows[-2] == (13 if self.chinese else 11) + self.enabled, "language or flight label")
            flight = name.startswith("flight-")
            self.flights += flight
            steady = flight and self.flights > 120
            metrics = meter(rows, w, h, steady=steady)
            if flight:
                self.flight.append(dict(frame=self.flights, elapsedNs=self.elapsed, requested=requested,
                                        emitted=self.emitted, dropped=requested - self.emitted, **metrics))
            y = h * (.51 - .2 * self.lift**2 * (3 - 2 * self.lift)) + 6 * scale * sin(3 * self.elapsed / NS)
            require(abs(y - metrics["shipY"]) < .01, "flight height or reversal")
            if name in ("pause", "redraw"):
                require(rows == self.last_rows, "redraw changed command bytes")
            self.last_rows = rows
            sparks = quads(rows)[3:-2]
            nozzle = metrics["nozzle"]
        else:
            require(len(rows) == 10 * min(budget, len(self.live)), "second-view submission budget")
            sparks = quads(rows) if rows else []
            nozzle = h / 2
        keep = self.live if budget < 0 else self.live[:budget]
        require(len(sparks) == len(keep), "draw count is inconsistent with live particles")
        for index, (spark, (birth, ordinal, _)) in enumerate(zip(sparks, keep, strict=True)):
            require(spark.slot == 6 and spark.tag == 100 + index, "spark texture or submission order")
            trajectory(spark, ordinal, (self.elapsed - birth) / NS, w / 2, nozzle, scale)


def verify_spike(path):
    ledger, drops = Ledger(), []
    retained = 0
    with path.open("rb") as rows:
        for item, line in zip(spike_inputs(), rows, strict=True):
            sample = json.loads(line)
            require(item == sample["input"], "unexpected spike schedule")
            before = ledger.requested - ledger.emitted
            ledger.check(item, sample)
            if ledger.requested - ledger.emitted > before:
                drops.append(ledger.elapsed)
            if ledger.elapsed == 565_000_000:
                old = [p for p in quads(sample["rows"])[3:-2] if p.tint & 255 == 0]
                retained = len(old)
            if ledger.elapsed > 565_000_000:
                require(all(birth > 125_000_000 for birth, _, _ in ledger.live), "first burst not retired")
    require(drops == [540_000_000, 548_333_333, 556_666_666] and retained == 11,
            "unexpected full-pool timeline at 440 ms")
    return dict(dropTimesNs=drops, transparentAt440ms=retained, requested=ledger.requested,
                emitted=ledger.emitted, dropped=ledger.requested - ledger.emitted, live=len(ledger.live))


def verify(out: Path, trace=None):
    expected = list(inputs())
    require(json.loads((out / "inputs.json").read_bytes()) == expected, "wrong input schedule")
    sessions = {}
    with (out / "frames.jsonl").open("rb") as rows:
        for item, line in zip(expected, rows, strict=True):
            key = item["session"]
            if key not in sessions:
                sessions[key] = Ledger()
            try:
                sample = json.loads(line)
                require(item == sample["input"], "input mismatch")
                sessions[key].check(item, sample)
            except ValueError as error:
                raise ValueError(f"{key}/{item['name']}: {error}") from error
    reports = {}
    for width, height in SIZES:
        size = f"{width}x{height}"
        game, pressure = sessions[size + "/48"], sessions[size + "/2"]
        steady = game.flight[120:]
        require(game.flights == 240 and len(steady) == 120 and game.requested == game.emitted,
                "continuous flight incomplete")
        require(pressure.requested > pressure.emitted and len(pressure.live) == 2, "pressure/recovery missing")
        if trace is not None:
            for metrics in game.flight:
                trace.write(json.dumps(dict(size=size, **metrics)) + "\n")
        reports[size] = dict(flight=game.flights, steady=len(steady), peak=game.peak,
                             minLeft=min(m["left"] for m in steady), minRight=min(m["right"] for m in steady),
                             compared=game.compared, pressureDropped=pressure.requested - pressure.emitted)
    return dict(frames=len(expected), viewports=reports)
