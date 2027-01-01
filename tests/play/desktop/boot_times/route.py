"""A short prefix of the frozen player cards, shared by live and offline runs."""
from functools import cache
from itertools import islice
from pathlib import Path
import sys
from time import monotonic

FLOW = Path(__file__).resolve().parents[2] / "flow"
sys.path[:0] = [str(FLOW / part) for part in ("player_fall", "player_port", "player")]
import course
import pixels
import scenarios
from course import require
from player_window import Frame
from visual import View, art


@cache
def prepare(game, canvas):
    require(course.PINS == scenarios.PINS, "different frozen cards")
    if game == "Starfall":
        require(canvas == course.SIZE, "Starfall needs an unscaled 960x540 surface")
        card, plan = course.load_cards()["8"]
        events = tuple(islice(course.itinerary(card), 9))
        require(events[-1].name == "crossed-2", "unexpected flight card")
        return events, plan
    require(game == "Starport", "unexpected game")
    for slot in (7, 8, 9, 10, 11, 13):
        art(slot)  # Do not charge PNG decoding to the first process.
    return scenarios.cards()[canvas]


class Playback:
    """Read only original checksummed images, never consult a running process."""
    def __init__(self, folder, trace):
        self.folder, self.trace = folder, trace
        self.canvas, self.divisor = tuple(trace["canvas"]), trace["divisor"]
        self.steps, self.index = trace["steps"], 0

    def take(self, op, name):
        require(self.index < len(self.steps), f"missing event {name}")
        row = self.steps[self.index]
        self.index += 1
        require((row["op"], row["name"]) == (op, name), f"unexpected event at {name}")
        return row

    def read(self, name):
        step = self.take("capture", name)
        size = tuple(self.trace["size"])
        rgb = pixels.Frame(self.folder, step, size).pixels
        return Frame(self.folder / step["file"], size, self.divisor, rgb, step["time"])

    def tap(self, name, point):
        down = self.take("down", name + "-down")
        up = self.take("up", name + "-up")
        require(tuple(down["point"]) == tuple(up["point"]) == point
                and .038 <= up["time"] - down["time"] <= .45, f"wrong press {name}")
        return up["time"]


def sample(window, name, check):
    """Count the first matching exposure, including all the preceding misses on disk."""
    attempts = []
    for i in range(20):
        frame = window.read(f"{name}-{i:02}")
        try:
            value = check(frame)
        except ValueError as exc:
            attempts.append(str(exc))
        else:
            return frame.time, dict(name=frame.path.stem, misses=attempts, visible=value)
    raise ValueError(f"no visible {name} after {len(attempts)} samples: {attempts[-1]}")


def flight(window, confirmation):
    require(window.divisor == 1, "unscaled Starfall required")
    events, plan = prepare("Starfall", window.canvas)
    first, hangar = sample(window, "hangar", pixels.hangar)
    result = dict(first=first, hangar=hangar)
    if confirmation:
        return result
    launch = window.tap("launch", events[1].point)
    reset = plan["retry"]

    def entry(frame):
        return pixels.flight(frame, .12, reset, reset["x"])

    feedback, response = sample(window, "response", entry)
    result.update(feedback=feedback, response=response)
    stamps = {"launch": launch}
    previous = reset
    for event in events[2:]:
        name = event.name
        if isinstance(window, Playback):
            start = window.steps[window.index]["start"]
        else:
            window.until(event.deadline(stamps))
            start = monotonic()
        event.check_time(stamps, start)
        if event.point:
            stamps[name] = window.tap(name, event.point)
        else:
            frame = window.read(name)
            stamps[name] = frame.time
            if name == "entry":
                result[name] = entry(frame)
            else:
                cross = plan["crossings"][int(name[-1]) - 1]
                if name.startswith("steered-"):
                    result[name] = pixels.flight(frame, cross["step"]/100 - 1.2, previous, cross["x"])
                else:
                    result[name] = pixels.flight(frame, cross["step"]/100 + .32, cross)
                    previous = cross
        event.check_time(stamps, stamps[name])
    return result


def port(window, confirmation):
    left, _ = prepare("Starport", window.canvas)
    view = View(*window.canvas, window.divisor)
    header = f"P6\n{view.size[0]} {view.size[1]}\n255\n".encode()

    def inspect(frame, language):
        return view.inspect(header + frame.pixels, language, False, "ground")

    first, ground = sample(window, "ground", lambda frame: inspect(frame, "en"))
    result = dict(first=first, ground=ground)
    if not confirmation:
        window.tap("zh", left)
        feedback, response = sample(window, "response", lambda frame: inspect(frame, "zh"))
        result.update(feedback=feedback, response=response)
    return result


def drive(window, game, confirmation):
    result = (flight if game == "Starfall" else port)(window, confirmation)
    if isinstance(window, Playback):
        require(window.index == len(window.steps), "unexpected extra action")
    return result
