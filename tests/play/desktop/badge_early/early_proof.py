"""Recompute the flight, private image and release-to-feedback invariants."""
import base64
import json
import re
from pathlib import Path

from replay import KINDS, encode, require, snapshot

SAFE = "LRLRLRLR"


def routes(profile, version):
    cases = dict(eight=SAFE, six="RLLRLRLR", seven="RRLRLRLR", late6="LRLRLRRL", late7="LRLRLRLL",
                 other="LRLRLRRL", exit=SAFE, loss="LRLRLLRL", leave=SAFE, unclaimed=SAFE)
    if (profile, version) == ("pack", "B"):
        cases["slow"] = SAFE
    return cases


def schedule(route, stop=2500):
    pickups = [200 + 300 * i for i, (lane, want) in enumerate(zip(route, SAFE, strict=True))
               if lane == want and 200 + 300 * i <= stop]
    return len(pickups), {i + 3: tick for i, tick in enumerate(pickups) if i >= 3 and tick < 2000}


def sweep():
    winners = []
    for mask in range(256):
        gems, plan = schedule("".join("LR"[(mask >> wave) & 1] for wave in range(8)))
        if gems >= 6:
            winners.append(dict(mask=mask, gems=gems, due=plan[gems]))
    return dict(winners=winners, boundary=[dict(elapsed=19.99, counts=[6, 7, 8]),
                                          dict(elapsed=20, counts=[]), dict(elapsed=20.01, counts=[])])


def elapsed(begin, end, frequency):
    require(0 < begin <= end and frequency > 0, "disordered clock")
    return (end - begin) * 1000 / frequency


def latency(start, end, frequency):
    value = elapsed(start, end, frequency)
    require((end - start) * 1000 <= frequency * 750, "late feedback")
    return value


def images(request, count, minimum):
    require(re.fullmatch("[0-9a-f]{32}", request), "wrong request")
    ok = count >= minimum
    ticket = dict(requestId=request, won=True, crystals=count, minimum=minimum,
                  state="claimed" if ok else "rejected")
    pending = dict(ticket, state="pending")
    return [encode("credential", pending), encode("ledger", dict(balance=0, requests=[pending])),
            encode("ledger", dict(balance=int(ok), requests=[ticket])),
            encode("progress", ticket), encode("credential", ticket)]


def drafts(raw, queued, minimum):
    files = {name: base64.b64decode(content, validate=True) for name, content in raw["images"].items()}
    require(files.keys() == raw["flushed"].keys() and len(files) == 5 * len(queued) <= 15, "wrong file count")
    batches = {}
    ids = set()
    for name, data in files.items():
        doc = json.loads(data)
        kind, obj = doc["kind"], doc["data"]
        ticket = obj["requests"][0] if kind == "ledger" else obj
        count = ticket["crystals"]
        require(re.fullmatch(re.escape(KINDS[kind]) + r"\.[0-9a-f]{32}\.tmp", name)
                and queued[count] <= raw["flushed"][name] <= raw["closedAt"], "bad private write")
        if count not in batches:
            req = ticket["requestId"]
            ids.add(req)
            batches[count] = images(req, count, minimum)
    require(batches.keys() == queued.keys() and len(ids) == len(queued)
            and sorted(files.values()) == sorted(data for batch in batches.values() for data in batch),
            "private images mismatch")
    return files, batches


def verify(raw, save, mode, route, version):
    require((raw["mode"], raw["route"]) == (mode, route)
            and raw["sweep"] == (sweep() if mode == "eight" else None), "different route or cutoff")
    gems, plan = schedule(route, 1200 if mode == "exit" else 2500)
    require([(q["gems"], q["tick"]) for q in raw["queued"]] == list(plan.items()), "wrong preparation schedule")
    queued = {q["gems"]: q["time"] for q in raw["queued"]}
    minimum = 6 if version == "A" else 8
    files, batches = drafts(raw, queued, minimum)
    require(not list(save.rglob("*.tmp")), "leaked private file")
    empty = dict(requestId="", won=False, crystals=0, minimum=0, state="unclaimed")
    initial = {k: encode(k, dict(balance=0, requests=[]) if k == "ledger" else empty) for k in KINDS}
    for phase in ("empty", "before"):
        require({path.name: path.read_bytes() for path in (save / phase).iterdir()} ==
                {Path(KINDS[k]).name: image for k, image in initial.items()}, "premature credit")
    start, end, freq = raw["claimAt"], raw["verdictAt"], raw["frequency"]
    answer = dict(gems=gems, files=len(files), frames=raw["frames"], updateMaxMs=raw["updateMax"],
                  closeMs=elapsed(raw["closeAt"], raw["closedAt"], freq))
    if mode in ("loss", "exit", "leave", "unclaimed"):
        require(start == end == 0 and not raw["moves"] and snapshot(save) == initial, "unclicked publication")
    else:
        batch = batches[gems]
        moves = raw["moves"]
        require([files[m["source"]] for m in moves] == batch, "mixed drafts or repeated publication")
        last = start
        for m, data in zip(moves, batch, strict=True):
            require(m["target"] == KINDS[json.loads(data)["kind"]]
                    and raw["flushed"][m["source"]] <= start <= last <= m["time"] <= end <= raw["closeAt"],
                    "invalid publication order or late flush")
            last = m["time"]
        require(snapshot(save) == dict(ledger=batch[2], progress=batch[3], credential=batch[4]),
                "wrong final receipt")
        ok = gems >= minimum
        require((raw["face"], raw["stars"]) == ((0x83f7bbff, 12) if ok else (0xff98abff, 0)),
                "wrong displayed decision")
        answer.update(due=plan[gems], feedbackMs=latency(start, end, freq), outcome="owned" if ok else "denied")
    if mode in ("slow", "other", "exit"):
        begin, resume = raw["blockedAt"], raw["resumedAt"]
        blocked = elapsed(begin, resume, freq)
        require(resume <= raw["closedAt"], "unfinished writer")
        if mode == "slow":
            require(blocked >= 3700 and raw["during"] >= 280 and queued[8] <= begin < resume <= start
                    and elapsed(queued[8], start, freq) >= 8000, "no in-flight slow flush")
        elif mode == "other":
            require(queued[8] <= begin < start <= end < resume, "another batch delayed claim")
        else:
            require(queued[6] <= begin < raw["closeAt"] < resume, "exit did not await writer")
        answer.update(blockedMs=blocked, framesDuring=raw["during"])
    return answer
