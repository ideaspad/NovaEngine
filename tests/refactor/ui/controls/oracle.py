"""RFUI-02. Verify the control events from a relocated native SDK.

Use --exe <ui_controls_cases.exe> --out <new external directory>. Composition
events and presentation receipts are supplied by the caller, without OS input.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess


NONE = 2**32 - 1
PASS, BLOCK, RECEIVE = 0, 1, 2
OK, INVALID, TREE, MISSING, STALE, NOT_PRESENTED, UNAVAILABLE = 0, 1, 2, 4, 7, 8, 9
EMPTY, PENDING, READY, FAILED = 0, 1, 2, 3
FIRST = 0xF100000000000001


def event(label, row=NONE, action=0, policy=RECEIVE):
    return ["event", label, policy, row, action]


def blocked(label, row=NONE):
    return event(label, row, policy=BLOCK)


def status(label, code=OK):
    return ["status", label, code]


def edit(label, focus, active, text, preedit=""):
    return ["edit", label, focus, active, text.encode().hex(), preedit.encode().hex()]


def expected():
    yield status("text focus")
    yield ["keyboard", 1, 1, 27, 30, 210, 48]
    yield status("compose")
    yield edit("composing", 1, 1, "奖", "励")
    yield status("truncated input", INVALID)
    yield edit("preedit retained", 1, 1, "奖", "励")
    yield edit("restyled", 1, 1, "奖", "励")
    yield status("cancel")
    yield edit("cancelled", 1, 1, "奖")
    yield status("after cancel", STALE)
    yield status("compose again")
    yield status("commit")
    yield status("replay commit", STALE)
    yield edit("committed", 1, 1, "奖励")
    yield status("before focus change")
    yield status("switch")
    yield edit("unfocused", 2, 0, "奖励")
    yield status("late commit", STALE)
    yield status("before blur")
    yield edit("blurred", NONE, 0, "奖励")
    yield status("late composition", STALE)
    yield edit("backspace", 1, 1, "奖")

    # Enter activates the focused control. The first Escape cancels only
    # preedit. The second requests dismissal. Neither releases the pointer.
    yield event("before modal", 0)
    yield ["focus", "modal entry", 2]
    # A click outside the modal still identifies the blocking layer.
    yield blocked("outside modal", 1)
    yield blocked("covered capture")
    yield status("behind modal", UNAVAILABLE)
    yield ["focus", "next", 3]
    yield event("enter", 3, 1050)
    yield ["focus", "wrap", 2]
    yield ["focus", "previous", 3]
    yield status("modal composition")
    yield blocked("escape edit")
    yield edit("modal cancelled", 2, 1, "")
    yield status("late modal text", STALE)
    yield event("escape panel", 1, 1099)
    yield event("press on top", 3)
    yield ["focus", "restored", 0]
    yield blocked("release after close")
    yield event("press after close", 0)
    yield event("release once", 0, 1017)
    yield blocked("repeat release")

    yield event("down", 1)
    yield blocked("outside")
    yield event("down before blur", 1)
    yield blocked("release after blur")
    yield event("down before disable", 1)
    yield blocked("release on disabled")
    yield blocked("disabled hit", 1)
    yield blocked("disabled press", 1)
    yield blocked("disabled release")
    yield event("before revoke", 1)
    yield blocked("release after rebind")
    yield event("before generation", 1)
    yield blocked("release after generation")
    yield event("before action", 1)
    yield blocked("release after action")
    yield event("new press", 1)
    yield event("new release", 1, 2017)

    yield event("press before focus", 0)
    yield status("move focus")
    yield ["focus", "programmatic", 1]
    yield blocked("release after focus")
    yield event("press before navigation", 0)
    yield event("navigate", 1)
    yield ["focus", "keyboard", 1]
    yield blocked("release after navigation")
    yield event("pointer one", 0)
    yield event("pointer two", 1)
    yield ["focus", "two pointers", 1]
    yield blocked("unrelated release")
    yield event("first pointer up", 0, 1017)
    yield event("second pointer up", 1, 1018)

    yield status("negative offset", INVALID)
    yield event("outside scroller", policy=PASS)
    yield event("before scroll", 1)
    yield status("request scroll")
    yield event("pending scroll", 1, 11)
    yield status("failed scroll", NOT_PRESENTED)
    yield event("after failed scroll", 1, 11)
    yield ["offsets", 0, 0, 40]
    yield event("scrolled", 2, 12)
    yield blocked("release after scroll")

    # Three lifetimes of one slot. Keep the first generation while B is
    # pending. Require a third distinct generation even when A returns.
    yield event("list clip", policy=PASS)
    yield event("first press", 1)
    yield status("request A")
    yield ["image", "A pending", FIRST, PENDING, 0, "A"]
    yield status("empty key", TREE)
    yield status("duplicate key", TREE)
    yield status("jump")
    yield ["image", "B pending presentation", FIRST, PENDING, 0, "A"]
    yield status("list failure", NOT_PRESENTED)
    yield ["image", "A retained", FIRST, PENDING, 0, "A"]
    yield ["window", 6, 90000]
    yield ["image", "B empty", FIRST + 3000, EMPTY, 0, "B"]
    yield event("B under pointer", 1, 901)
    yield blocked("release after recycle")
    yield status("late A", STALE)
    yield ["image", "B after late A", FIRST + 3000, EMPTY, 0, "B"]
    yield status("request B")
    yield status("load failed", MISSING)
    yield ["image", "B failed", FIRST + 3000, FAILED, 0, "B"]
    yield status("retry B")
    yield status("late failed request", STALE)
    yield ["image", "B retrying", FIRST + 3000, PENDING, 0, "B"]
    yield status("resolved B")
    yield status("duplicate B", STALE)
    yield ["image", "B ready", FIRST + 3000, READY, 43, "B"]
    yield event("press B", 1)
    yield event("release B", 1, 901)
    yield blocked("duplicate release B")
    yield status("request A again")
    yield status("stale A after return", STALE)
    yield status("stale B after return", STALE)
    yield ["image", "A recycled", FIRST, PENDING, 0, "A2"]
    yield status("resolved new A")
    yield ["image", "A ready", FIRST, READY, 46, "A2"]

    # Keep the initial 117 observations as a replayable prefix.
    yield event("old down", 0)
    yield event("first fresh down", 0)
    yield event("first fresh up", 0, 1001)
    yield event("next down", 0)
    yield event("next up", 0, 1001)

    yield edit("initial modal edit", 2, 1, "")
    for label in ("modal blur", "modal repaint", "modal repaint again"):
        yield edit(label, NONE, 0, "")
    yield status("late modal commit", STALE)
    yield status("explicit modal focus")
    yield edit("modal focus returned", 2, 1, "")
    yield event("resume by tab", 2)
    yield edit("modal tab returned", 2, 1, "")
    yield event("resume by click", 2)
    yield event("modal edit up", 2)
    yield edit("modal click returned", 2, 1, "")

    yield ["focus", "middle", 2]
    yield ["focus", "top", 4]
    yield ["focus", "after removing middle", 2]
    yield event("surviving top", 2, 1004)
    yield ["focus", "skip removed layer", 0]
    yield event("base restored", 0, 1001)

    yield edit("before pending blur", 2, 1, "")
    yield status("late display after blur", STALE)
    yield ["shown after blur", 1]
    yield edit("after stale display", NONE, 0, "")
    yield edit("after replacement", NONE, 0, "")
    yield status("recover focus")
    yield edit("after explicit focus", 2, 1, "")


def verify(raw: bytes) -> int:
    lines = raw.decode("utf-8").splitlines()
    wanted = list(expected())
    if len(lines) != len(wanted):
        raise ValueError(f"Expected {len(wanted)} records, got {len(lines)}")
    generations = {}
    for number, (line, reference) in enumerate(zip(lines, wanted), 1):
        actual = json.loads(line)
        if reference[0] == "image":
            if not isinstance(actual, list) or len(actual) != len(reference):
                raise ValueError(f"Record {number} has an invalid image layout")
            slot, value = reference[-1], actual[-1]
            if type(value) is not int or not 0 < value < 2**64:
                raise ValueError(f"Record {number} has an invalid generation")
            if slot not in generations and value in generations.values():
                raise ValueError(f"Record {number} reused a stale image generation")
            reference[-1] = generations.setdefault(slot, value)
        if json.dumps(actual, allow_nan=False) != json.dumps(reference):
            raise ValueError(f"Record {number} expected {reference!r}, got {actual!r}")
    return len(lines)


def run(exe: Path, out: Path) -> dict:
    exe = Path(exe).resolve(strict=True)
    out = Path(out).resolve()
    if any((parent / "scripts/agent_claims.py").is_file() for p in (out, exe) for parent in p.parents):
        raise ValueError("Use an external SDK consumer and a fresh external output directory")
    out.mkdir(parents=True)
    binary = hashlib.sha256(exe.read_bytes()).hexdigest()
    events = out / "events.jsonl"
    with events.open("wb") as stdout, (out / "stderr.log").open("wb") as stderr:
        subprocess.run([exe], cwd=out, stdout=stdout, stderr=stderr, timeout=30, check=True)
    if hashlib.sha256(exe.read_bytes()).hexdigest() != binary:
        raise ValueError("Consumer changed during execution")
    raw = events.read_bytes()
    summary = {"task": "RFUI-02-CASES", "scope": "installed C++ controls with caller-supplied CPU events",
               "executable": str(exe), "binarySha256": binary, "records": verify(raw),
               "eventsSha256": hashlib.sha256(raw).hexdigest()}
    (out / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return summary


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    options = parser.parse_args()
    print(json.dumps(run(options.exe, options.out)))
