"""Seal a pre-play oracle. Import only the two public PLCASE-02 operation tables."""
import argparse
import hashlib
import json
import runpy
from pathlib import Path

PLCASE = Path(__file__).resolve().parents[2] / "acceptance"
PINS = {
    "starfall": "555ac3dee4cc63b7e9efca22cacca83ad012474739e9a9abb618ccb7ddc43080",
    "starport": "001af6fb4eefc6f29aa8405681256107d63be5356116be07288ddfdcf164eeae",
}


def digest(data):
    return hashlib.sha256(data).hexdigest()


def table(name):
    path = PLCASE / name / "routes.py"
    if digest(path.read_bytes().replace(b"\r\n", b"\n")) != PINS[name]:
        raise ValueError("PLCASE-02 baseline changed: " + name)
    return runpy.run_path(str(path))


def freeze():
    fall = table("starfall")
    port = table("starport")
    routes = {}
    for route in (*fall["BOUNDARIES"], "RLRLRLRL", "LLLLLLLL", "midpoint"):
        plan = fall["plan"](route)
        plan["awardA"] = int(plan["result"]["won"] and plan["result"]["gems"] >= 6)
        routes[route] = plan
    return {
        "format": "play.oracle.installed-a.v1", "source": PINS,
        "target": "Windows x64 D3D12, local only", "business": "A",
        "players": ["development", "player"],
        "inputs": "Normal down/up at displayed controls. Use coordinates for the actual viewport. "
                  "Never drive state. Logical step and intended timestamps are not observations.",
        "starfall": {
            "plans": routes, "pauseReference": fall["plan"]("LRLRLRLR", pause=True),
            "required": [*fall["BOUNDARIES"], "RLRLRLRL"],
            "checks": [
                "Hangar to Flight and back with fresh generation. Missing template preserves old scene. "
                "Activation failure after commit is reported. Repair and re-enter. Reject stale release.",
                "Ship placements 16,17,18 travel 20,20,20 over half a second at speed 40. "
                "Move 18 first and change only its speed to 80. Expect 20,20,40 in identity order. "
                "Reject invalid speed. Undo restores inheritance. Battle still runs at 100 Hz.",
                "Reach crossings using lane input. Check score = 100*gems + 50*kills. "
                "Pause after wave one. The pause button cannot switch lanes. Battle time and display "
                "freeze, resume without catch-up. New retry starts fresh including ship identity.",
                "Fresh local save per route. On wins tap claim before retry. Verify independent ledger "
                "delta and persistent once-only eligibility across retry. Losing runs cannot claim. "
                "Panel bonus stars, award and burst must be observed separately.",
                "In normal capacity, one credited event produces 12 particles, none alive after 500 ms. "
                "Duplicate response and redraw do not issue another grant or burst. "
                "Failed settlement produces no burst."
            ]
        },
        "starport": {
            "reference": port["routes"](),
            "checks": [
                "All five viewports start en ground, switch to zh, launch to air, switch to en, "
                "land, switch during descent, reach visibly stable ground, immediately fly again. "
                "Command text changes before landing. Check second instance and restart en ground.",
                "Check upward and downward reversals. At 400 ms from fully airborne descent, "
                "including release step, parameter = 1/25, 1.68192 px above floor at 1080x1800 "
                "excluding hover. In separate runs reverse or switch at zero delta. The switch run "
                "reaches ground only after next 100 ms. No automatic relaunch.",
                "No action for gap, drag across, stale press after capture/focus/layout loss. "
                "Fresh tap works. Width 378 to 420 only for settled zh launch. "
                "At height 1800 width 1080, (1010,1530) changes miss to hit. (1020,1530) stays miss.",
                "No new exhaust in descent, residual fades by 440 ms. At 120 Hz for 240 airborne "
                "frames, last 120 have at least 3 particles per side below nozzle with alpha >=64 "
                "and center offset >14 design px. Keep graphical and command evidence separate."
            ]
        },
        "trace": {
            "required": ["same session and instance", "viewport and presented layout", "input edges",
                         "hit", "action", "accept or reject", "request or change", "independent result",
                         "response frame separate from submit and readback"],
            "challenge": {
                "six gem real win and credited request": "occurred",
                "burst but missing ledger": "insufficient",
                "ledger confirms zero credit despite claim": "not occurred",
                "accepted language and independently shown labels": "occurred",
                "launch hit but rejected and remains grounded": "not occurred",
                "label says launch while still descending": "not landed",
                "missing evidence of flight or substituted picture": "insufficient"
            },
            "noReplay": "Disconnect or lose readback after credit. Query original command only. "
                        "Keep initial failure. First image retry only with control in same healthy "
                        "session and current frame after failed readback. After wrap at 32 commands, "
                        "stale frame or missing capability mark unavailable evidence. Never redo action."
        },
        "seal": [
            "For each game and both profiles pin project, declaration, assets, app ID, SDK, host, "
            "runtime, engine, bindings, framework, content and business A. Match installed bytes, "
            "actual entry, inputs and visible result. No source fallback or borrowing the other game.",
            "Wrong declaration, missing module and undeclared source dependency must fail. Restore, "
            "restart detached and recheck. Player verified externally, no development control.",
            "Record failures and uncovered cases. No evidence from other hosts, updates or other games."
        ]
    }


def encoded():
    return (json.dumps(freeze(), ensure_ascii=False, allow_nan=False, sort_keys=True,
                       separators=(",", ":")) + "\n").encode("utf-8")


if __name__ == "__main__":
    cli = argparse.ArgumentParser(description=__doc__)
    cli.add_argument("target", type=Path)
    cli.add_argument("--verify", action="store_true")
    args = cli.parse_args()
    data = encoded()
    if args.verify:
        if args.target.read_bytes() != data:
            cli.error("oracle mismatch")
    else:
        with args.target.open("xb") as stream:
            stream.write(data)
    print(digest(data), str(args.target))
