"""Edit a disposable installed S4 preview in-place. One visible window per game, no compilation."""
from __future__ import annotations

import argparse
from hashlib import sha256
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import edit_timing
from reload_case import (HERE, HANGAR, PORT, SHIP, VIEW, button, check_host, click, copy_app,
                         digest, hangar, inventory, original_png, pins, read, require, save, scene,
                         state, template, verify_window)


def revision(inputs, changed):
    paths = {name.removeprefix("project/"): pin for name, pin in inputs.items()
             if name in ("project/nova.project.json", "project/types.json", "project/assets.ids.json")
             or name.startswith("project/Assets/") and name.endswith(".json")}
    for name, raw in changed.items():
        if name.startswith("project/"):
            require(raw is not None, "missing content cannot be published")
            paths[name.removeprefix("project/")] = sha256(raw).hexdigest()
    value = sha256()
    for name in sorted(paths, key=lambda key: key.encode("utf-16be")):
        value.update(name.encode() + b"\0" + bytes.fromhex(paths[name]))
    return value.hexdigest()


class Session:
    """Replay uses no host. The same independently specified operations consume saved primary data."""

    def __init__(self, game, work, installed, live=None, *, timing=False):
        self.game, self.work, self.installed, self.live = game, work, installed, live
        self.app = work / "preview"
        self.inputs = read(work / "inputs.json")
        self.start = live.start if live else installed["start"]
        check_host(self.start, self.inputs)
        self.paths = read(self.app / "application.json")["slots"]
        table = pins(game)["p"]
        require(self.paths == list(table) and all(self.inputs["art/" + k] == v for k, v in table.items()),
                "not the frozen p theme")
        self.original = {name: (self.app / name).read_bytes() for name in
                         ((HANGAR, SHIP, "art/sky.png") if game == "starfall" else
                          (PORT, "art/11.png", "art/15.png"))}
        self.changed, self.visible = dict(self.original), dict(table)
        self.count, self.clock, self.completion = 0, 0, 0
        self.refresh, self.session = 0, self.start["session"]
        self.revision = revision(self.inputs, self.changed)
        self.sessions = {self.session}
        require(self.start["identity"]["contentRevision"] == self.revision, "initial project changed")
        self.edits, self.failures, self.samples = [], [], {}
        self.calls = [] if timing else None
        self.data = dict(game=game, pid=self.start["pid"], inputs=digest(work / "inputs.json"),
                         edits=self.edits, rejected=self.failures, samples=self.samples)

    def replace(self, name, raw, *, measure=False):
        old = self.changed[name]
        require(old != raw, f"no change to {name}")
        def pin(data):
            return None if data is None else sha256(data).hexdigest()
        self.edits.append(dict(beforeFrame=self.count + 1, file=name, before=pin(old), after=pin(raw)))
        if self.live:
            path = self.app / name
            require((path.read_bytes() if path.exists() else None) == old, f"concurrent edit {path}")
            if raw is None:
                # Preserve the exact template outside the app until the recovery step.
                path.rename(self.work / "withdrawn.json")
            elif old is None:
                require((self.work / "withdrawn.json").read_bytes() == raw, "withdrawn template changed")
                (self.work / "withdrawn.json").rename(path)
            elif measure:
                edit_timing.measure(self.calls, self.edits[-1], path.write_bytes, raw)
            else:
                path.write_bytes(raw)
            require((path.read_bytes() if path.exists() else None) == raw, f"source reread {path}")
        self.changed[name] = raw

    def frame(self, name, elapsed=0, *, f5=False, error=False, sample=False, mouse=None):
        if self.live:
            f = self.live.frame(name, elapsed, sample=sample, mouse=mouse, f5=f5)
        else:
            f = self.installed["frames"][self.count]
        self.count += 1
        self.clock += elapsed
        require(f["name"] == name and f["number"] == self.count and f["elapsed"] == elapsed
                and f["clock"] == self.clock, f"{name}: wrong step")
        self.refresh += int(f5)
        require(f["refresh"] == self.refresh and bool(f.get("reloadError")) is error,
                f"{name}: reload error {f.get('reloadError')}")
        if error:
            self.failures.append(dict(name=name, reason=f["reloadError"]))
        before, images = self.revision, dict(self.visible)
        if f5 and not error:
            self.revision = revision(self.inputs, self.changed)
            for path, raw in self.changed.items():
                if path.startswith("art/"):
                    self.visible[path[4:]] = sha256(raw).hexdigest()
        require(f["changedImages"] == sum(images[k] != v for k, v in self.visible.items()),
                f"{name}: wrong image update count")
        if self.revision != before or images != self.visible:
            require(f["session"] not in self.sessions, f"{name}: reused session")
            self.sessions.add(f["session"])
            self.session = f["session"]
        require(f["session"] == self.session and f["contentRevision"] == self.revision ==
                state(f)["revision"], f"{name}: mixed project generation")
        require(f["imagePins"] == [self.visible[path] for path in self.paths], f"{name}: wrong visible PNG set")
        receipt = f["receipt"]
        require(receipt["submitted"] == receipt["presented"] == receipt["readback"] == 1
                and receipt["completion"] > self.completion and receipt["records"] * 10 == len(f["rows"]),
                f"{name}: unconfirmed display")
        self.completion = receipt["completion"]
        if mouse:
            edge, = f["edges"]
            kind, x, y = mouse
            require((edge["kind"], edge["code"], edge["x"], edge["y"]) ==
                    (2 if kind == "down" else 3, 1, x, y) and edge["hasPosition"] and not edge["injected"],
                    f"{name}: wrong pointer edge")
        else:
            require(not f["edges"], f"{name}: unexpected pointer edge")
        if sample:
            self.samples[name] = dict(number=self.count, screen=f["screen"], rgba=f["sha256"])
        return f

    def tap(self, name, x, y, sample=False):
        self.frame(name + "-down", mouse=("down", x, y))
        return self.frame(name, mouse=("up", x, y), sample=sample)

    def finish(self):
        require(self.changed == self.original and self.visible == pins(self.game)["p"], "rollback incomplete")
        require(inventory(self.app) == self.inputs, "a file survived rollback or an assembly changed")
        if self.installed:
            require(self.count == len(self.installed["frames"]), "unexpected extra frames")
        return dict(self.data, frames=self.count, refresh=self.refresh, sessions=len(self.sessions),
                    restored=True, passed=True)


def identical(a, b):
    require(a["sha256"] == b["sha256"] and a["screen"] == b["screen"] and a["rows"] == b["rows"],
            f"{a['name']} and {b['name']} did not present the same image")


def isolated(work, a, b, width, height, box):
    """Require a pixel change in the specified half-open box and no change outside."""
    left, top, right, bottom = box
    images = [(work / "window/output" / f["filename"]).read_bytes() for f in (a, b)]
    require(all(len(i) == width * height * 4 for i in images), "wrong logical image size")
    changed = 0
    for y in range(height):
        offset = y * width * 4
        row, other = [data[offset:offset + 4 * width] for data in images]
        if row == other:
            continue
        require(top <= y < bottom and row[:left * 4] == other[:left * 4] and
                row[right * 4:] == other[right * 4:], f"change outside {box} at y={y}")
        changed += sum(row[x:x+4] != other[x:x+4] for x in range(left * 4, right * 4, 4))
    require(changed and a["screen"] != b["screen"], f"no visible change in {box}")
    return changed


def art(s):
    """Validate publication, failed replacement and rollback without touching a game clock."""
    port = s.game == "starport"
    basename = "15.png" if port else "sky.png"
    target = "art/11.png" if port else "art/sky.png"
    q = original_png(s.game, "q", basename)
    original = s.frame("original", sample=True)
    if port:
        # The only p/q difference in Starport is an unused button texture.
        s.replace("art/15.png", q)
        unused = s.frame("unused-q", f5=True, sample=True)
        identical(original, unused)
        s.replace("art/15.png", s.original["art/15.png"])
    s.replace(target, q)
    changed = s.frame("visible-q", f5=True, sample=True)
    require(original["rows"] == changed["rows"] and original["sha256"] != changed["sha256"]
            and original["screen"] != changed["screen"], "expected different pixels from identical draw commands")
    if port:
        s.data["buttonImageChanges"] = isolated(s.work, original, changed, 1080, 1800, (621, 1454, 999, 1606))
    s.replace(target, q[:24])
    failed = s.frame("bad-png", f5=True, error=True, sample=True)
    identical(changed, failed)
    s.replace(target, s.original[target])
    restored = s.frame("restore-png", f5=True, sample=True)
    identical(original, restored)


def timed_pair(s, baseline):
    """Measure clean single-file changes separately from the existing compound fault cases."""
    fall = s.game == "starfall"
    path = HANGAR if fall else PORT
    raw = s.changed[path]
    candidate = scene(raw, s.game, 80 if fall else 420, first=fall)
    for action, data in zip(edit_timing.KINDS, (candidate, raw), strict=True):
        s.replace(path, data, measure=True)
        name = "timed-" + action
        final = s.frame(name, f5=True, sample=True)
        if fall:
            for i in range(5):
                final = s.frame(f"{name}-{i+1}", 100_000_000, sample=i == 4)
            hangar(final, (40, 40, 80 if action == "edit" else 40), first=True)
        else:
            button(final, True, 420 if action == "edit" else 378)
    identical(baseline, final)


def flight(s):
    base = s.original[HANGAR]
    template0 = s.original[SHIP]
    shifts = s.data["halfSecond"] = {}

    def half(name, speeds=(40, 40, 40), first=False):
        for i in range(5):
            f = s.frame(f"{name}-{i + 1}", 100_000_000, sample=i == 4)
        shifts[name] = hangar(f, speeds, first=first)
        return f

    original = half("initial")
    s.replace(HANGAR, scene(base, s.game, first=True))
    s.frame("reorder", f5=True)
    moved = half("first", first=True)
    if s.calls is not None:
        timed_pair(s, moved)
    # A malformed PNG and an otherwise valid scene are one rejected publication.
    s.replace(HANGAR, scene(base, s.game, 80, first=True))
    s.replace("art/sky.png", b"bad-png")
    retained = s.frame("bad-png-valid-scene", f5=True, error=True, sample=True)
    identical(moved, retained)
    hangar(retained, first=True)
    s.replace("art/sky.png", s.original["art/sky.png"])
    s.frame("reload-80", f5=True)
    edited = half("edited", (40, 40, 80), True)
    s.data["topBayChanges"] = isolated(s.work, moved, edited, 960, 540, (0, 66, 960, 186))

    s.replace(HANGAR, scene(base, s.game, -1, first=True))
    failed = s.frame("negative-speed", f5=True, error=True, sample=True)
    identical(edited, failed)
    hangar(failed, (40, 40, 80), first=True)
    s.replace("art/sky.png", original_png(s.game, "q", "sky.png"))
    identical(edited, s.frame("valid-png-bad-scene", f5=True, error=True, sample=True))
    s.replace("art/sky.png", s.original["art/sky.png"])

    for label, value in (("fixed", 60), ("undo-fix", 80), ("inherit", None)):
        s.replace(HANGAR, scene(base, s.game, value, first=True))
        s.frame("reload-" + label, f5=True)
        result = half(label, (40, 40, value or 40), True)
        if label != "fixed":
            identical(edited if value else moved, result)
    for label, value in (("prefab", 60), ("default", None)):
        s.replace(SHIP, template(template0, value))
        s.frame("reload-" + label, f5=True)
        half(label, (value or 15,) * 3, True)
    s.replace(SHIP, template0)
    s.replace(HANGAR, base)
    s.frame("restore-source", f5=True)
    restored = half("restored")
    identical(original, restored)
    s.replace(SHIP, None)
    denied = s.tap("missing-template", 480, 490, sample=True)
    request = state(denied)["request"]
    require(request["target"] == "Flight" and request["status"] == "rejected"
            and request.get("committed") is None and request["error"], request)
    require(all(denied["observation"][k] == restored["observation"][k] for k in ("world", "load")),
            "a failed handoff replaced the hangar")
    identical(restored, denied)
    hangar(denied)
    s.replace(SHIP, template0)
    # Deliberately launch from the edited hangar, then check the original 100 Hz clock.
    s.replace(HANGAR, scene(base, s.game, 80, first=True))
    s.frame("repair", f5=True)
    identical(edited, half("ready", (40, 40, 80), True))
    launch = s.tap("launch", 480, 490, sample=True)
    require(state(launch)["screen"] == "Playing" and state(launch)["ticks"] == 0
            and state(launch)["request"]["status"] == "committed", "retry did not start a fresh battle")
    for i in range(5):
        action = s.frame(f"flight-{i}", 100_000_000, sample=i == 4)
        require(state(action)["ticks"] == (i + 1) * 10, "hangar speed changed combat")
    s.data["mission"] = dict(rejection=request, restored=state(launch)["request"], ticks=state(action)["ticks"])
    s.replace(HANGAR, base)


def port(s):
    base = s.original[PORT]

    def tap(name, x, action=None, sample=False):
        result = s.tap(name, x, 1530, sample)
        click(result, action)
        return result

    button(tap("english-outside", 1010), False, 378)
    original = tap("chinese", 270, "language", True)
    button(original, True, 378)
    before = tap("before", 1010, sample=s.calls is not None)
    button(before, True, 378)
    if s.calls is not None:
        timed_pair(s, before)
    s.replace(PORT, scene(base, s.game, 541))
    error = s.frame("bad-width", f5=True, sample=True, error=True)
    button(error, True, 378)
    identical(original, error)
    s.replace(PORT, scene(base, s.game, 420))
    s.replace("art/11.png", b"invalid")
    rejected = s.frame("bad-png-valid-width", f5=True, sample=True, error=True)
    button(rejected, True, 378)
    identical(original, rejected)
    s.replace("art/11.png", s.original["art/11.png"])
    wide = s.frame("wide", f5=True, sample=True)
    button(wide, True, 420)
    s.data["widthChanges"] = isolated(s.work, original, wide, 1080, 1800, (600, 1454, 1020, 1606))
    button(tap("boundary", 1020, sample=True), True, 420)
    button(tap("english", 270, "language"), False, 378)
    button(tap("english-miss", 1010), False, 378)
    button(tap("chinese-again", 270, "language"), True, 420)
    launched = tap("inside", 1010, "flight", True)
    button(launched, True, 378, launched=True, grounded=False)
    for i in range(5):
        at = s.frame(f"lift-{i}", 100_000_000, sample=i == 4)
    require(state(at)["height"] == 1, "never rose")
    button(tap("airborne-miss", 1010), True, 378, launched=True, grounded=False)
    down = tap("descend", 810, "flight")
    button(down, True, 378, grounded=False)
    for i in range(5):
        at = s.frame(f"landing-{i}", 100_000_000, sample=i >= 3)
        button(at, True, 420 if i == 4 else 378, grounded=i == 4)
    s.replace(PORT, base)
    undo = s.frame("undo", f5=True, sample=True)
    button(undo, True, 378)
    button(tap("undone-miss", 1010, sample=True), True, 378)
    s.data["flight"] = dict(launch=launched["observation"]["decision"],
                            descent=down["observation"]["decision"], grounded=state(at)["grounded"])


def exercise(session):
    art(session)
    (flight if session.game == "starfall" else port)(session)
    return session.finish()


def verify(out):
    cfg = read(out / "preview/application.json")
    capture = read(out / "window/capture.json")
    verify_window(out / "window", capture)
    timed = (out / edit_timing.FILE).exists()
    result = exercise(Session(cfg["project"], out, capture, timing=timed))
    result["capture"] = digest(out / "window/capture.json")
    if timed:
        result["timing"] = edit_timing.summarize(out, result, agent=False)
    return result


def run(app, out, *, timing=False):
    sys.path.insert(0, str(HERE.parent / "driver"))
    from window import Window
    game, before = copy_app(app, out / "preview", out)
    size, divisor = VIEW[game]
    with Window(out / "preview", out / "window", canvas=size, divisor=divisor) as live:
        session = Session(game, out, None, live, timing=timing)
        result = exercise(session)
    require(inventory(app) == before, "origin changed")
    result["capture"] = digest(out / "window/capture.json")
    if timing:
        save(out / edit_timing.FILE, session.calls)
        result["timing"] = edit_timing.summarize(out, result, agent=False)
    require(result == verify(out), "offline replay disagrees")
    return save(out / "report.json", result)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--timing", action="store_true", help="record or display save-to-screen observations")
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("--app", type=Path)
    source.add_argument("--verify", metavar="REPORT_SHA256")
    args = parser.parse_args()
    output = args.out.resolve()
    if args.app:
        print(run(args.app.resolve(strict=True), output, timing=args.timing))
    else:
        require(args.verify == digest(output / "report.json"), "evidence changed")
        actual, expected = verify(output), read(output / "report.json")
        require(actual == expected, "evidence changed")
        if "timing" in actual:
            edit_timing.equal(actual["timing"], expected["timing"])
        print(edit_timing.output(output, args.verify, args.timing))
