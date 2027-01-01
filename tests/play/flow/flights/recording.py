"""Replay the installed-A action stream against a visible window or an immutable capture."""
from contextlib import contextmanager
import json
from pathlib import Path

from flight_proof import WIDTH, HEIGHT, digest, image, ledger, require, rows


def save(path, data):
    with path.open("xb") as out:
        out.write(data)


def archived(folder):
    raw = (folder / "capture.json").read_bytes()
    report = json.loads(raw)
    require(report["closed"] is True and report["returncode"] == 0 and not report.get("error")
            and not report["queries"] and report["pid"] == report["start"]["pid"],
            "interrupted or unrelated session")
    for name, pin in report["logs"].items():
        file = (folder / name).resolve(strict=True)
        require(file.parent == folder.resolve() and digest(file.read_bytes()) == pin, f"changed log {name}")
    frames = report["frames"]
    commands = (folder / "commands.txt").read_bytes().splitlines()
    replies = [json.loads(b) for b in (folder / "replies.jsonl").read_bytes().splitlines()]
    # The desktop driver appends its own foreground, DPI and placement measurements
    # after receiving the host's start message. Check every original field.
    require(len(commands) == len(frames)+1 and commands[-1] == b"stop" and len(replies) == len(frames)+2
            and replies[0]["pid"] == report["pid"]
            and all(report["start"][k] == value for k, value in replies[0].items())
            and replies[-1] == report["exit"]
            and replies[-1]["frames"] == len(frames), "unmatched host replies")
    for i, (encoded, reply, f) in enumerate(zip(commands[:-1], replies[1:-1], frames, strict=True), 1):
        require(json.loads(encoded) == dict(op="step", number=i, elapsed=f["elapsed"], sample=f["sample"],
                                            dropReadback=False, disconnect=False),
                f"unexpected command {i}")
        require(all(f.get(k) == value for k, value in reply.items()) and
                reply["number"] == i and reply["observation"] == f["observation"] and reply["rows"] == f["rows"],
                f"changed reply {i}")
    return report, digest(raw)


class Session:
    def __init__(self, folder, local, driver):
        self.folder = folder
        self.driver = driver
        if driver:
            start = driver.start
        else:
            archive, self.capture_pin = archived(folder)
            start, self.frames = archive["start"], archive["frames"]
        self.start = start
        self.save = Path(start["saveRoot"])
        if driver:
            require(self.save.resolve().is_relative_to(local.resolve()), "save escaped the isolated user folder")
        require(start["application"] == "starfall" and start["profile"] == "preview" and start["version"] == "A",
                "expected the installed Starfall A preview")
        require((start["logicalWidth"], start["logicalHeight"], start["divisor"]) == (WIDTH, HEIGHT, 1)
                and (start["width"], start["height"]) == (WIDTH, HEIGHT), "wrong Starfall viewport")
        self.number = self.ticket = self.clock = self.samples = self.refresh = 0
        self.ledgers = {}
        self.last = None

    def step(self, name, elapsed=0, *, mouse=None, sample=False, f5=False):
        try:
            if self.driver:
                f = self.driver.frame(name, elapsed, mouse=mouse, sample=sample, f5=f5)
            else:
                f = self.frames[self.number]
            self.number += 1
            self.clock += elapsed
            self.refresh += int(f5)
            require((f["name"], f["number"], f["clock"], f["elapsed"]) ==
                    (name, self.number, self.clock, elapsed), "wrong sequence or clock")
            require(f["session"] == self.start["session"] and f["sample"] is sample and
                    f["refresh"] == self.refresh and f["requestedElapsed"] == elapsed and
                    f["cancelCount"] == 0 and not f["faulted"], "changed session, interrupted or stale frame")
            if mouse:
                edge, = f["edges"]
                direction, x, y = mouse
                require((edge["kind"], edge["code"], edge["x"], edge["y"]) ==
                        (2 if direction == "down" else 3, 1, x, y)
                        and edge["hasPosition"] and not edge["injected"]
                        and f["held"] is (direction == "down"), "wrong pointer delivery")
            else:
                require(not f["edges"], "unexpected input")
            rc = f["receipt"]
            require(rc["submitted"] == rc["presented"] == rc["readback"] == 1
                    and rc == f["gpu"] and rc["completion"] > self.ticket, "missing or repeated presentation")
            self.ticket = rc["completion"]
            rows(f)
            if sample:
                image(self.folder, f)
                self.samples += 1
            require(not f.get("reloadError"), f.get("reloadError"))
            self.last = f
            return f
        except Exception as exc:
            raise ValueError(f"{name}, frame {self.number}: {exc}") from exc

    def tap(self, name, point, *, elapsed=0, sample=True):
        self.step(name + "-down", mouse=("down", *point))
        return self.step(name, elapsed, mouse=("up", *point), sample=sample)

    def check_book(self, name, prior=None):
        path = self.folder / (name + ".ledger.json")
        if self.driver:
            raw = (self.save / "badge/ledger/ledger.json").read_bytes()
            save(path, raw)
        self.ledgers[name] = ledger(path.read_bytes(), prior)

    @contextmanager
    def deny_writer(self):
        # The game's local writer must take a non-shared handle. An existing
        # reader forces a genuine sharing violation without altering the book.
        if self.driver:
            with (self.save / "badge/.writer").open("rb"):
                yield
        else:
            yield

    @contextmanager
    def withhold_template(self, copy):
        if not self.driver:
            yield
            return
        require(copy == self.folder.parent / "recovery-copy", "unexpected installation")
        src = copy / "project/Assets/ship.json"
        backup = self.folder / "missing-ship.json"
        require(src.resolve(strict=True).is_relative_to(copy.resolve()), "template outside the copy")
        original = src.read_bytes()
        save(backup, original)
        src.unlink()
        try:
            yield
        finally:
            save(src, original)
        require(src.read_bytes() == original, "failed to restore original template")

    def summary(self):
        if self.driver:
            _, self.capture_pin = archived(self.folder)
        else:
            require(self.number == len(self.frames), "unexpected trailing frames")
        return dict(frames=self.number, samples=self.samples, ledgers=self.ledgers,
                    session=self.start["session"], host=self.start["host"],
                    capturePin=self.capture_pin)
