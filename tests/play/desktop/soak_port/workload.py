"""Starport A/B pack soak. All deadlines and event timestamps are monotonic seconds."""
from hashlib import sha256
from math import isfinite
from pathlib import Path
from runpy import run_path
import sys
from time import monotonic


PORT = Path(__file__).resolve().parents[2] / "flow/player_port"
sys.path.insert(0, str(PORT))
try:
    from visual import View, require
    cards = run_path(str(PORT / "scenarios.py"))["cards"]
finally:
    sys.path.pop(0)

CANVAS = (1080, 1800)
HOLD, SWITCH, CLIMB, SETTLE = .06, .35, 1.45, 2.7
BACKGROUND, RESUMED = .8, .3
RESTORE_EVERY = 36


def _stride(divisor):
    # One pair per ~46 s on a 540x900 client. At 1:1 each P6 costs
    # 5,832,017 bytes, so preserve every recovery and the last landing.
    return 36 if divisor == 1 else 9


def drive(window, deadline, oracle):
    """Finish the last round even when the deadline falls during suspension."""
    require(isfinite(deadline) and tuple(window.canvas) == CANVAS, "invalid Starport run")
    left, right = cards(Path(oracle))[CANVAS]
    stride = _stride(window.divisor)
    window.wait(.45)
    index = 0
    while True:
        prefix = f"port-{index + 1:04}-"
        if index % stride == 0:
            window.read(prefix + "pad")
        # B only permits another launch after a displayed ground switch.
        window.tap(prefix + "zh", left, HOLD)
        window.wait(SWITCH)
        window.tap(prefix + "launch", right, HOLD)
        window.wait(CLIMB)
        if index % RESTORE_EVERY == 0:
            window.minimize(BACKGROUND)
            window.wait(RESUMED)
        if index % stride == 0:
            window.read(prefix + "high")
        window.tap(prefix + "en", left, HOLD)
        window.wait(SWITCH)
        window.tap(prefix + "land", right, HOLD)
        window.wait(SETTLE)
        if monotonic() >= deadline:
            window.read("port-settled")
            return
        index += 1


def verify(folder, trace, oracle, *, profile="pack"):
    """Check route evidence after the common player verifier has bound the process."""
    require(profile in ("pack", "preview") and trace["profile"] == profile
            and trace["health"]["application"] == "starport"
            and tuple(trace["canvas"]) == CANVAS, "wrong player")
    if profile == "preview":
        require(trace.get("schema") == "nova.play.realtime-preview.v1"
                and trace["health"].get("profile") == profile, "wrong preview identity")
    view = View(*CANVAS, trace["divisor"])
    require(view.size == tuple(trace["size"]), "wrong Starport client size")
    stride = _stride(view.divisor)
    left, right = cards(Path(oracle))[CANVAS]
    rows = trace["steps"]
    cycles, extra = divmod(sum(row["op"] == "up" for row in rows), 4)
    require(cycles and not extra, "incomplete flight cycle")
    queue = iter(rows)
    previous = trace["ready"]
    foreground, pauses, frames, rounds = [], [], {}, []
    active = rows[0]["start"]

    def take(name, op, delay):
        nonlocal previous
        item = next(queue, None)
        require(item and (item["name"], item["op"]) == (name, op)
                and "error" not in item, f"wrong action at {name}")
        start, end = item["start"], item["time"]
        require(previous <= start <= end and isfinite(end)
                and start - previous >= delay - .002, f"wrong timing at {name}")
        previous = end
        return item

    def tap(name, point, delay):
        scale = view.divisor
        client = tuple((v + scale // 2) // scale for v in point)
        for op, wait, down in (("down", delay, True), ("up", HOLD, False)):
            step = take(name + "-" + op, op, wait)
            require(tuple(step["point"]) == point and tuple(step["client"]) == client
                    and tuple(step["logical"]) == tuple(v * scale for v in client)
                    and step["message"] == (513 if down else 514) and step["flags"] == int(down)
                    and step["heldBefore"] is (not down) and step["heldAfter"] is down,
                    f"wrong input at {name}")

    def shot(name, airborne, delay):
        step = take(name, "capture", delay)
        require(step["file"] == name + ".ppm", f"wrong frame name at {name}")
        raw = (Path(folder) / step["file"]).read_bytes()
        require(len(raw) == step["bytes"] and sha256(raw).hexdigest() == step["sha256"],
                f"changed frame at {name}")
        try:
            observed = view.inspect(raw, "zh" if airborne else "en", airborne,
                                    "air" if airborne else "ground")
        except ValueError as exc:
            raise ValueError(f"{name}: {exc}") from exc
        frames[name] = dict(time=step["time"], sha256=step["sha256"], **observed)

    for index in range(cycles):
        prefix = f"port-{index + 1:04}-"
        wait = SETTLE if index else .45
        if index % stride == 0:
            shot(prefix + "pad", False, wait)
            wait = 0
        tap(prefix + "zh", left, wait)
        ground_switch = previous
        tap(prefix + "launch", right, SWITCH)
        launch = previous
        wait = CLIMB
        if index % RESTORE_EVERY == 0:
            n = len(pauses) + 1
            loss = take(f"minimize-{n}", "minimize", CLIMB)
            back = take(f"restore-{n}", "restore", BACKGROUND)
            require(loss["minimized"] is True and loss["foreground"] is False
                    and loss["heldBefore"] is False and back["minimized"] is False
                    and back["foreground"] is True and back["heldAfter"] is False,
                    f"missing focus transition at {prefix}")
            foreground.append(dict(start=active, end=loss["start"]))
            pauses.append(dict(start=loss["start"], minimized=loss["time"],
                               restoring=back["start"], end=back["time"]))
            active = back["time"]
            wait = RESUMED
        if index % stride == 0:
            shot(prefix + "high", True, wait)
            wait = 0
        tap(prefix + "en", left, wait)
        air_switch = previous
        tap(prefix + "land", right, SWITCH)
        rounds.append(dict(groundSwitchUp=ground_switch, launchUp=launch, airSwitchUp=air_switch,
                           landUp=previous, sampled=index % stride == 0, restored=index % RESTORE_EVERY == 0))
    shot("port-settled", False, SETTLE)
    require(next(queue, None) is None, "unexpected input after landing")
    foreground.append(dict(start=active, end=previous))
    return dict(cycles=cycles, taps=4 * cycles, captures=len(frames), restores=len(pauses),
                foreground=foreground, pauses=pauses, frames=frames, rounds=rounds)
