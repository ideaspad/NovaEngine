"""Live ordered quads from the text compositor and virtualized Starport list."""
from build import require
from window import Window


def exercise(args):
    name = args.case.title()
    size = (960, 540) if name == "Text" else (432, 720)
    with Window(args, args.out / "client", args.source, name, "Starport / " + name, size) as win:
        report = text(win) if name == "Text" else items(win)
        return dict(report, pid=win.pid, frames=win.seq)


def text(win):
    def inspect(f, expected, ink):
        v = f["view"]
        require(v["lines"] == expected and v["coverage"] == ink and f["confirmation"]["status"] == "Ok", v)
        require(f["receipt"]["records"] > 128, "text did not exercise the long batch")
        return f

    def click(label, point, clicks):
        down, up = win.tap(label, point)
        v = up["view"]
        require(v["clicks"] == clicks and v["lastActionTick"] == down["number"] and v["focused"] == 0,
                (label, v))
        return up

    first = inspect(win.frame("two-lines"), 2, 2293)
    click("two-top", (19, 13), 1)
    click("two-bottom", (63, 43), 2)
    rejected = win.frame("narrow-refused", op="width", value=74, reject=True)
    # The direct UiSession accepts only an increasing submission. Zero from
    # the producer-side refusal is stale and must leave the old action live.
    require(rejected["confirmation"]["status"] == "Stale", rejected["confirmation"])
    old = win._trace["frames"][-2]
    for edge in ("down", "up"):
        check = win.frame("old-" + edge, mouse=(edge, 96, 40), reject=True)
        require(check["confirmation"]["status"] == "Stale", "invalid submission was published")
    require(check["view"]["clicks"] == 3 and check["view"]["lastActionTick"] == old["number"],
            "failed candidate replaced the accepted button")
    narrow = inspect(win.frame("three-lines"), 3, 2286)
    for index, point in enumerate(((19, 13), (15, 43), (15, 74)), 4):
        click(f"three-{index - 3}", point, index)
    cropped = inspect(win.frame("clipped", op="height", value=77), 3, 1978)
    miss = win.tap("outside", (15, 85))[1]
    require(miss["view"]["clicks"] == 6, "clip edge was interactive")
    click("last-visible", (15, 74), 7)
    unclip = inspect(win.frame("unclip", op="height", value=128), 3, 2286)
    restored = inspect(win.frame("restored", op="width", value=100), 2, 2293)
    require(unclip["sha256"] == narrow["sha256"] != cropped["sha256"] and
            restored["sha256"] == first["sha256"] != narrow["sha256"], "glyph restoration")
    click("confirm", (63, 43), 8)
    return dict(lines=[2, 3, 3, 3, 2], ink=[2293, 2286, 1978, 2286, 2293], clicks=8)


def items(win):
    def state(f, top, focus, count):
        c = f["confirmation"]
        require((c["top"], c["focused"], c["upper"], c["lower"], c["activations"]) ==
                (top, focus, top, top + 1, count), (f["name"], c))
        return c

    upper, lower = (216, 292), (216, 380)
    state(win.frame("first"), 0, 0, 0)
    state(win.frame("load-image", op="image", value=0), 0, 0, 0)
    state(win.frame("press", mouse=("down", *upper)), 0, 0, 0)
    broken = win.frame("duplicate-key", op="duplicate", reject=True)
    state(broken, 0, 0, 0)
    require(broken["view"]["result"] == "InvalidTree" and not broken["rows"], "duplicate key not refused")
    first = state(win.frame("release", mouse=("up", *upper), op="jump", value=0), 0, 0, 1)
    require(first["lastActivated"] == 0, "wrong first item")
    state(win.frame("old-press", mouse=("down", *upper)), 0, 0, 1)
    state(win.frame("jump", op="jump", value=4093), 4092, 4093, 1)
    late = win.frame("stale-release", op="late", mouse=("up", *upper))
    state(late, 4092, 4093, 1)
    require(late["view"]["result"] == "Stale", "late image accepted")
    failed = win.frame("failed-scroll", op="move", value=1, reject=True)
    state(failed, 4092, 4093, 1)
    require(failed["confirmation"]["status"] == "NotPresented", failed["confirmation"])
    state(win.frame("focus-4094"), 4093, 4094, 1)
    state(win.frame("focus-4095", op="move", value=1), 4094, 4095, 1)
    key = state(win.frame("enter", op="activate"), 4094, 4095, 2)
    require(key["lastActivated"] == 4095, "wrong navigation key")
    for i, point in enumerate((upper, lower)):
        f = win.tap(f"click-{4094 + i}", point)[1]
        c = state(f, 4094, 4094 + i, 3 + i)
        require(c["lastActivated"] == 4094 + i, "wrong virtualized key")
    return dict(activations=4, last=4095, image=late["view"]["result"], duplicate=broken["view"]["result"])
