"""Validate the ordered CPU events. A bad in-memory definition never counts as game traffic."""
from hashlib import sha256


def need(value, reason):
    if not value:
        raise ValueError(reason)


def pin(raw):
    return sha256(raw).hexdigest()


def route(game):
    if game == "starfall":
        phases = ("construct start firstUpdate launchDown launchUp enter battle settlement "
                  "returnDown returnUp hangar dispose negative end")
        tap = [(True, 480, 490), (False, 480, 490)]
        steering = [(down, x, 400) for x in [336, 624] * 4 for down in (True, False)]
        steps = dict(firstUpdate=[(3101, 8)], enter=[(2100, None)], battle=[(2100, None)],
                     settlement=[(3110, None), (3406, None)], hangar=[(3101, 8)])
        return phases.split(), tap + steering + tap, steps
    need(game == "starport", "unsupported game")
    phases = ("construct start firstUpdate languageDown languageUp translated launchDown launchUp "
              "flight landDown landUp descent dispose negative end")
    taps = [(down, x, 1530) for x in (270, 810, 810) for down in (True, False)]
    steps = dict(firstUpdate=[(7, 7), (11, 11)], translated=[(7, 8), (11, 13)],
                 flight=[(11, 14)], descent=[(11, 13)])
    return phases.split(), taps, steps


def summarize(events, game, hashes):
    phases, taps, seen = route(game)
    need(len(hashes) == 2 and len(set(hashes)) == 2, "expected two distinct startup definitions")
    frame = stamp = 0
    groups, edges, sprites, starts = {}, [], {}, {}
    phase = pending = rejected = None
    for e in events:
        kind = e["kind"]
        need(type(e["time"]) is int and e["time"] >= stamp and type(e["frames"]) is int
             and e["frames"] >= frame, "regressing clock")
        stamp, frame = e["time"], e["frames"]
        if pending:
            need(kind in ("success", "failure") and (e["path"], frame) == (pending["path"], pending["frames"]),
                 "missing or unpaired result")
            row = dict(file=e["path"], pin=pending["value"], frame=frame, outcome=kind)
            groups[phase][-1].append(row)
            pending = None
        elif kind == "phase":
            phase = e["name"]
            need(phase not in starts and phase in phases, "repeated phase")
            starts[phase], groups[phase] = frame, []
        elif kind == "graph":
            need(phase and e["stack"] and not rejected, "no graph context")
            groups[phase].append([])
        elif kind == "attempt":
            need(groups[phase] and e["path"].endswith(".json") and not rejected, "orphan definition")
            pending = e
        elif kind == "edge":
            offset = frame - starts[phase]
            if phase == "battle":
                index = len(edges) - 2
                need(0 <= index < 16 and offset == 1 + index // 2 * 300 + index % 2, "flight control tick")
            else:
                need(offset == 1 and phase.endswith("Down" if e["down"] else "Up"), "tap boundary")
            edges.append((e["down"], e["x"], e["y"]))
        elif kind == "sprite":
            sprites.setdefault(phase, []).append((e["tag"], e["value"]))
        else:
            need(kind == "rejected" and phase == "negative" and rejected is None
                 and e["code"] == "invalid_json", "unexpected event")
            rejected = e["path"]
    need(not pending and list(starts) == phases and starts["construct"] == 0 and edges == taps,
         "missing phase, action or outcome")
    need(set(sprites) == set(seen), "missing sprite evidence")
    for name, expected in seen.items():
        values = sprites[name]
        need(len(values) == len(expected) and all(t == a and v != 2**32 - 1 and (b is None or v == b)
             for (t, v), (a, b) in zip(values, expected)), "wrong state at " + name)

    # Both projects currently ship one startup pack with a scene and a prefab.
    # Check each graph against the catalog, without assuming the launch re-reads it.
    need(len(groups["start"]) == 2 and len(groups["negative"]) == 1, "unexpected controls")
    reference = groups["start"][0]
    names = [r["file"] for r in reference]
    need(len(set(names)) == 2 and names == sorted(names) and sorted(r["pin"] for r in reference) == sorted(hashes),
         "definition inventory")
    records = {}
    for name, following in zip(phases, phases[1:]):
        length = starts[following] - starts[name]
        if name in ("enter", "hangar"):
            need(int(name == "hangar") <= length <= (9 if name == "hangar" else 8), "transition length")
        else:
            wanted = dict(firstUpdate=1, battle=2499, settlement=1, flight=100, descent=100, translated=1)
            need(length == wanted.get(name, int(name.endswith(("Down", "Up")))), "frame count at " + name)
        bad = name == "negative"
        rows = []
        for graph in groups[name]:
            need(len(graph) == 2, "partial graph")
            for i, r in enumerate(graph):
                fault = bad and i == 1
                need(r["file"] == names[i] and r["pin"] == (pin(b"{") if fault else reference[i]["pin"])
                     and r["outcome"] == ("failure" if fault else "success"), "definition mismatch")
            rows.extend(graph)
        failures = sum(r["outcome"] == "failure" for r in rows)
        records[name] = dict(graphs=len(groups[name]), frames=length, attempts=len(rows),
                             succeeded=len(rows)-failures, failed=failures, definitions=rows)
    need(rejected == names[-1], "wrong negative control")
    negative = records.pop("negative")
    return dict(phases=records, negative=negative)
