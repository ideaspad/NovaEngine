"""One sealed A/B client. Minimize during capture, exercise Escape and reopen."""
import argparse
from datetime import datetime
import json
import os
from pathlib import Path, PureWindowsPath
from runpy import run_path
from time import monotonic

PLAY = Path(__file__).resolve().parents[3]
boot = run_path(str(PLAY / "desktop/boot_times/run.py"))
from route import View, course, pixels, scenarios

release, update, require = boot["release"], boot["update"], boot["require"]
read, save, digest = boot["read"], boot["save"], boot["digest"]
ROUTES = release["ROUTES"]
SCHEMA = "nova.play.windows.input-recovery.v1"
ESCAPE = dict(message=0x100, key=27, data=0x00010001)  # WM_KEYDOWN, VK_ESCAPE, one press
SUSPEND = .8


class Recovery:
    escape = False

    def __enter__(self):
        require(not boot["desktop"]._Desktop().find(None, None, "Nova.Application.Surface", None),
                "another game window is open")
        self.trace["surfaceClearAt"] = monotonic()
        return super().__enter__()

    def observe(self, name):
        frame = self.read(name)
        captured = self._visible()
        origin, size = self._api.geometry(self.hwnd)
        self.trace["steps"][-1]["clientState"] = dict(
            captured=captured, origin=origin, size=size, dpi=self._api.dpi(self.hwnd),
            hwnd=self.hwnd, pid=self.pid, time=monotonic())
        return frame

    def _close(self):
        if not self.escape or "error" in self.trace:
            return super()._close()
        try:
            require(not self._visible() and self.hwnd == self._lookup(), "wrong Escape target")
            key = dict(ESCAPE, hwnd=self.hwnd, pid=self.pid, start=monotonic())
            self.trace["escape"] = key
            require(self._api.post(self.hwnd, key["message"], key["key"], key["data"]),
                    "could not post Escape")
            self.trace.update(closeRequested=True, closeTime=monotonic())
            code = self._child.wait(timeout=12)
            key["exited"] = monotonic()
            self.returncode = self.trace["exitCode"] = code
            require(code == 0 and not (self.work / "stderr.log").stat().st_size, "unclean Escape exit")
        except BaseException:
            # The original close path is only cleanup. It cannot turn an error into a pass.
            if self._child is not None and self._child.poll() is None:
                self.trace["fallback"] = True
                super()._close()
            raise


class Pack(Recovery, boot["Window"]):
    pass


class Preview(Recovery, boot["PreviewWindow"]):
    pass


def controls(game, canvas, oracle):
    if game == "Starfall":
        card, plan = course.load_cards(oracle)["8"]
        require(canvas == course.SIZE, "unexpected flight canvas")
        return course.POINTS[card["steps"][0]["tap"]], plan["retry"]
    require(game == "Starport" and canvas == (1080, 1800), "unexpected port canvas")
    return scenarios.cards(oracle)[canvas][1], None


def itinerary(game, first):
    # Delays follow the previous completed action. Neither game needs a clock override.
    yield "capture", "initial", .55
    if first:
        yield "down", "old-down", 0
        yield "capture", "pressed", .22
        yield "minimize", "minimize-1", 0
        yield "restore", "restore-1", SUSPEND
        yield "capture", "cleared", .18
        yield "up", "late-up", .04
        yield "capture", "unchanged", .35
    yield "down", "fresh-down", 0
    yield "capture", "fresh-pressed", .22
    yield "up", "fresh-up", 0
    yield "capture", "active", .35 if game == "Starfall" else 1.25
    yield "capture", "continuing", .52


def drive(window, game, first, point):
    for op, name, delay in itinerary(game, first):
        if op == "restore":  # minimize() includes the wait and foreground reacquisition
            continue
        if delay:
            window.wait(delay)
        if op == "minimize":
            window.minimize(SUSPEND)
        elif op == "capture":
            window.observe(name)
        else:
            getattr(window, op)(name, point)
    window.escape = first


def check_state(trace, step, held, limit):
    state = step["clientState"]
    require(state["captured"] is held and state["pid"] == trace["pid"] and state["hwnd"] == trace["hwnd"]
            and type(state["dpi"]) is int and state["dpi"] == trace["dpi"] > 0
            and state["size"] == trace["size"] and state["origin"] == trace["origin"]
            and step["buffered"] <= state["time"] <= limit, "changed window, DPI or capture")


def check_steps(trace, game, first, point):
    steps = trace["steps"]
    expected = list(itinerary(game, first))
    require(len(steps) == len(expected), "extra or missing operation")
    prior = trace["observations"][0]["time"]
    held = False
    for i, (op, name, delay) in enumerate(expected):
        step = steps[i]
        require((step["op"], step["name"]) == (op, name) and step["start"] >= prior + delay - .002,
                f"wrong action or missing dwell at {name}")
        prior = step["time"]
        if op == "capture":
            limit = steps[i+1]["start"] if i+1 < len(steps) else trace["observations"][-1]["start"]
            check_state(trace, step, held, limit)
            prior = step["clientState"]["time"]
        elif op == "minimize":
            require(held and step["heldBefore"] is True and step["minimized"] is True
                    and step["foreground"] is False, "press not interrupted")
            held = False
        elif op == "restore":
            require(step["heldAfter"] is False and step["minimized"] is False
                    and step["foreground"] is True, "capture survived restore")
        else:
            down = op == "down"
            require(tuple(step["point"]) == point and step["heldBefore"] is held
                    and step["heldAfter"] is down and step["result"] == 0
                    and (step["message"], step["flags"]) == (513 if down else 514, int(down)),
                    f"incorrect edge {name}")
            held = down
    require(len(trace["idle"]) == 1 + int(first), "missing focus observation")


def check_exit(trace, first):
    require(trace["exitCode"] == 0 and trace["closeRequested"] is True
            and not {"forcedStop", "error", "fallback", "closeError"}.intersection(trace), "unclean stop")
    if not first:
        require("escape" not in trace, "unexpected second Escape")
        return
    key = trace["escape"]
    require(all(key[k] == v for k, v in ESCAPE.items()) and key["pid"] == trace["pid"]
            and key["hwnd"] == trace["hwnd"] and trace["observations"][-1]["time"] <= key["start"]
            <= trace["closeTime"] <= key["exited"] <= trace["end"]
            and key["exited"] - trace["closeTime"] <= 12.1, "unverified Escape")


def launch(image, held):
    # The LAUNCH legend moves three pixels down while held, even before release.
    if not held:
        return pixels.hangar(image)
    image.check("pressed launch", (419, 468, 559, 503), (6, 36, 58), 670, 720, (439, 479, 544, 496))
    return {"pressed": True}


def inspect(game, folder, trace, reset):
    view = View(*trace["canvas"], trace["divisor"]) if game == "Starport" else None
    pictures = {}
    for row in trace["steps"]:
        if row["op"] != "capture":
            continue
        name = row["name"]
        held = name in ("pressed", "fresh-pressed")
        playing = name in ("active", "continuing")
        if view:
            data = (folder / row["file"]).read_bytes()
            result = view.inspect(data, "en", playing, "air" if playing else "ground", held)
        else:
            require(trace["divisor"] == 1, "Starfall must be 1:1")
            image = pixels.Frame(folder, row, tuple(trace["size"]))
            if playing:
                expected = .35 if name == "active" else .90
                result = pixels.flight(image, expected, reset, reset["x"])
            else:
                result = launch(image, held)
        pictures[name] = result
    if not view:
        require(pictures["continuing"]["markerSeconds"] > pictures["active"]["markerSeconds"],
                "battle did not advance")
    return pictures


def check_pair(rows):
    a, b = rows
    require(a["end"] < b["start"] and datetime.fromisoformat(a["birth"]) < datetime.fromisoformat(b["birth"])
            and a["local"] == b["local"] and a["dpi"] == b["dpi"] and a["size"] == b["size"],
            "overlap, same process or changed account/display")


def evaluate(out, oracle, public_pin, route, version):
    plan = read(out / "plan.json")
    require(plan["schema"] == SCHEMA and plan["publicPin"] == public_pin and plan["route"] == route
            and plan["version"] == version and plan["oracle"] == course.PINS, "wrong release or route")
    # Use the same sealed A input and B candidate validation as the cold-launch driver.
    files = boot["check_inputs"](out, dict(plan, schema=boot["SCHEMA"], runs=1))
    game, profile = ROUTES[route]
    app = read(out / "application.json")
    canvas = (app["width"], app["height"])
    point, reset = controls(game, canvas, oracle)
    inputs = plan["inputs"]
    ready = update.publish(inputs, None, out) if version == "B" else None
    require(bool(ready) == (out / "stage.json").is_file(), "unexpected staging state")
    rows = []
    for name, first in (("interrupt", True), ("reopen", False)):
        folder = out / name
        state = out / (name + "-selection")
        if ready:
            before, after = (update.snapshot(inputs, None, state, tag) for tag in ("before", "after"))
            require(before["generation"] == (1 if first else 3), "unexpected slot generation")
            update.verify_chain(inputs, ready, before, after, first=first)
            if first:
                confirmed = after
            else:
                require(before == confirmed, "confirmed slot changed between processes")
        else:
            require(not state.exists(), "A cannot have a selection log")
        health = update.health(inputs, folder, version, first=first)
        trace = read(folder / "capture.json")
        require(trace["profile"] == profile and tuple(trace["canvas"]) == canvas and trace["app"] == plan["app"]
                and trace["argv"] == [str(PureWindowsPath(plan["app"]) / (game + ".exe"))]
                and trace["exePin"] == inputs["exePin"] and trace["modulePin"] == inputs["A"]["modulePin"]
                and trace["manifestPin"] == inputs["A"]["manifestPin"], "different executable or canvas")
        boot["profile_check"](folder, trace, health, files, update.expected(inputs, version))
        check_steps(trace, game, first, point)
        check_exit(trace, first)
        pictures = inspect(game, folder, trace, reset)
        rows.append(dict(run=name, pid=trace["pid"], birth=health["startUtc"], local=trace["local"],
                         start=trace["start"], end=trace["end"], health=trace["healthPin"],
                         generation=health["generation"], size=trace["size"], dpi=trace["dpi"],
                         divisor=trace["divisor"], exitCode=trace["exitCode"], escape=trace.get("escape"),
                         pictures=pictures))
    check_pair(rows)
    return dict(route=route, version=version, publicPin=public_pin, runs=rows)


def record(args, out):
    require(not out.exists() and not out.is_relative_to(update.ROOT), "use a fresh external directory")
    public = args.public.resolve(strict=True)
    cfg, receipt, matrix = release["release"](public, args.public_pin)
    release["separate"](out, matrix, public.parent, args.oracle)
    game, profile = ROUTES[args.route]
    client = release["validate"](cfg, receipt, matrix, game, profile)
    config = read(client.app / "application.json")
    canvas = (config["width"], config["height"])
    point, _ = controls(game, canvas, args.oracle)
    out.mkdir(parents=True)
    for dest, src in (("public.json", public), ("receipt.json", Path(cfg["receipt"])),
                      ("matrix.json", public.with_name("matrix.json")),
                      ("application.json", client.app / "application.json"),
                      ("manifest.json", client.app / "business/manifest.json")):
        (out / dest).write_bytes(src.read_bytes())
    plan = dict(schema=SCHEMA, route=args.route, version=args.version, publicPin=args.public_pin,
                inputs=client.inputs, app=str(client.app), oracle=course.PINS)
    save(out / "plan.json", plan)
    boot["check_inputs"](out, dict(plan, schema=boot["SCHEMA"], runs=1))
    os.environ.update(NOVA_TEST_PLAYER_FOCUS="restore", NOVA_CAPTURE_FLOATING="1")
    local = out / "local"
    if args.version == "B":
        root = local / "Nova" / game.lower() / profile
        root.mkdir(parents=True)
        update.publish(client.inputs, root, out, client)
    for name, first in (("interrupt", True), ("reopen", False)):
        window = (Pack if profile == "pack" else Preview)(
            client.app, out / name, canvas, local=local, expected_business=update.expected(client.inputs, args.version))
        state = out / (name + "-selection")
        if args.version == "B":
            state.mkdir()
            update.snapshot(client.inputs, window.save_root, state, "before", client)
        with window:
            drive(window, game, first, point)
        if args.version == "B":
            update.snapshot(client.inputs, window.save_root, state, "after", client)
    client.check()


def replay(out, pin, oracle, public_pin, route, version):
    stored = release["pinned"](out / "report.json", pin)
    require(stored["inventory"] == boot["inventory"](out), "different evidence inventory")
    result = evaluate(out, oracle, public_pin, route, version)
    require(json.loads(json.dumps(result, allow_nan=False)) == stored["result"], "different replay")
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    commands = parser.add_subparsers(dest="action", required=True)
    live = commands.add_parser("live", allow_abbrev=False)
    check = commands.add_parser("replay", allow_abbrev=False)
    for cmd in (live, check):
        cmd.add_argument("--public-pin", required=True)
        cmd.add_argument("--out", type=Path, required=True)
        cmd.add_argument("--oracle", type=Path, required=True)
        cmd.add_argument("--route", choices=ROUTES, required=True)
        cmd.add_argument("--version", choices=("A", "B"), required=True)
    live.add_argument("--public", type=Path, required=True)
    live.add_argument("--exclusive-desktop", action="store_true", required=True)
    check.add_argument("--pin", required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    params = args.oracle, args.public_pin, args.route, args.version
    if args.action == "live":
        record(args, out)
        value = evaluate(out, *params)
        save(out / "report.json", dict(result=value, inventory=boot["inventory"](out)))
        pin = digest(out / "report.json")
    else:
        pin = args.pin
    result = replay(out, pin, *params)
    print(json.dumps(dict(ok=True, pin=pin, route=args.route, version=args.version,
                          processes=[{k: row[k] for k in ("pid", "size", "dpi", "generation", "exitCode")}
                                     for row in result["runs"]])))


if __name__ == "__main__":
    main()
