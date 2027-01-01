"""Capture the sealed S4 inputs on the installed preview app. No business setters."""
from __future__ import annotations

from hashlib import sha256
import json
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
PLAY = HERE.parents[1]
ORACLE_PIN = "b83f9ed7468ce2911cfcda9c8b31514e6efcff846ed0cb1d7194ffee1b75027e"
LEDGER_PATHS = ("ledger/ledger.json", "client/credential.json", "client/progress.json")
ROUTE = "LRLRLRRL"
STEP = 100_000_000


def need(value, reason):
    if not value:
        raise ValueError(reason)


def pin(raw):
    return sha256(raw).hexdigest()


def document(path, value):
    data = json.dumps(value, ensure_ascii=False, allow_nan=False, sort_keys=True, separators=(",", ":"))
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("xb") as stream:
        stream.write((data + "\n").encode())
    return pin(path.read_bytes())


def oracle(path):
    raw = path.read_bytes()
    need(pin(raw) == ORACLE_PIN, "Wrong independent reference")
    return json.loads(raw)


def inventory(path):
    return {p.relative_to(path).as_posix(): pin(p.read_bytes()) for p in sorted(path.rglob("*")) if p.is_file()}


def state(frame):
    return frame["observation"]["state"]


def snapshots(window, name):
    root = Path(window.start["saveRoot"]).resolve(strict=True)
    need(root.is_relative_to(window.work.resolve()), "Expected an isolated local profile")
    dest = window.work / "entries" / name
    for rel in LEDGER_PATHS:
        source = (root / "badge" / rel).resolve(strict=True)
        need(source.is_relative_to(root) and source.stat().st_size <= 1 << 16, "Invalid local record")
        path = dest / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as file:
            file.write(source.read_bytes())


def play_badge(win, plan):
    # Mouse presses and releases hit the same client pixels as the real controls.
    win.frame("boot")
    _, opened = win.tap("launch", (480, 490), sample=False)
    need(state(opened)["screen"] == "Playing" and state(opened)["ticks"] == 0, "Not in flight")
    actions = {a["step"]: (a["x"], a["y"]) for a in plan["actions"][1:-1]}
    for step in range(0, 2500, 10):
        if step in actions:
            win.tap(f"lane-{step}", actions[step], sample=False)
        last = win.frame(f"tick-{step + 10}", STEP, sample=step == 2490)
        need(state(last)["ticks"] == step + 10, f"Unexpected battle clock at {step + 10}")
    need(state(last)["screen"] == "Won" and state(last)["gems"] == 6, "Missing six-gem win")
    snapshots(win, "won")
    win.frame("hold", mouse=("down", 757, 366), sample=True)
    snapshots(win, "before")
    charged = win.frame("claim", 10_000_000, mouse=("up", 757, 366), sample=True,
                        drop_readback=True, disconnect=True)
    seq = charged["latestSeq"]
    snapshots(win, "after")
    win.query(seq)
    snapshots(win, "queried")
    win.supplement(seq)
    win.query(seq)
    win.supplement(seq)  # original supplement, no new presentation
    snapshots(win, "supplemented")
    for index, delta in enumerate((125, 125, 125, 126), start=1):
        win.frame(f"burst-{index}", delta * 1_000_000, sample=True)
    win.query(seq)
    snapshots(win, "settled")


def play_port(win, card):
    left, right = card["left"], card["right"]
    win.frame("ground", sample=True)
    win.tap("language-zh", left)
    win.tap("launch", right)
    for tick in range(1, 6):
        win.frame(f"up-{tick}", STEP, sample=True)
    win.tap("language-en", left)
    win.tap("land", right)
    for tick in range(1, 5):
        win.frame(f"down-{tick}", STEP, sample=True)
    # Do not sneak in an extra time step while pressing at the 400 ms boundary.
    win.tap("late-zh", left)
    win.frame("settled", STEP, sample=True)
    win.tap("relaunch", right)
    for tick in range(1, 6):
        win.frame(f"again-{tick}", STEP, sample=True)


def challenge(win, card):
    left, right = card["left"], card["right"]
    win.frame("ground", sample=True)
    win.frame("hold", mouse=("down", *right))
    win.frame("reject", mouse=("up", *right), f5=True, sample=True)
    win.tap("recovered", right)
    win.frame("rising", STEP, sample=True)
    _, lost = win.tap("picture", left, drop_readback=True)
    seq = lost["latestSeq"]
    win.frame("later", STEP, sample=True)
    win.supplement(seq)
    # The old entry must survive 31 more decisions, then expire on the 32nd.
    for i in range(1, 33):
        f = win.frame(f"wrap-{i}", mouse=("click", *left), sample=i in (31, 32))
        need(f["latestSeq"] == seq + i, f"Unexpected decision count at {i}")
        if i in (31, 32):
            win.query(seq)
    win.tap("fresh", left)


def readonly(win, card):
    win.frame("ground", sample=True)
    _, f = win.tap("picture", card["left"], drop_readback=True)
    win.query(f["latestSeq"])
    win.supplement(f["latestSeq"])


def record(app, work, discovery, refs, game):
    # Only this function imports the live driver. Offline checking doesn't open a window.
    sys.path.insert(0, str(PLAY / "flow/driver"))
    from window import Window

    if game == "Starfall":
        with Window(app, work / "badge", discovery=discovery, control=True) as win:
            play_badge(win, refs["starfall"]["plans"][ROUTE])
        snapshots(win, "closed")
    else:
        cards = refs["starport"]["reference"]["cards"]
        for name, run, card, divisor in (("port", play_port, cards[0], 2),
                                         ("limits", challenge, cards[-1], 1),
                                         ("readonly", readonly, cards[-1], 1)):
            with Window(app, work / name, tuple(card["viewport"]), divisor=divisor,
                        discovery=discovery, control=name != "readonly") as win:
                run(win, card)
