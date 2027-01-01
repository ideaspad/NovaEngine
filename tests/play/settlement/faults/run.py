"""Exercise Starfall local settlement across actual child termination and cold reads."""
import argparse
from hashlib import sha256
import json
from pathlib import Path
import sys
import traceback

sys.path.insert(0, str(Path(__file__).resolve().parent))
from driver import ROOT, Trial, build, dump, require

CUTS = [f"{when}-{op}" for op in ("credential", "send", "settle", "save", "confirm")
        for when in ("before", "after")]
FILES = {"credential": "client/credential.json", "progress": "client/progress.json", "ledger": "ledger/ledger.json"}
FIRST, SECOND = "r-001", "r-002"
SIX, EIGHT = "LRLRLRRL", "LRLRLRLR"


def receipt(state="unclaimed", request="", gems=0, minimum=0):
    return dict(state=state, requestId=request, won=bool(gems), crystals=gems, minimum=minimum)


def stored(t, credential, progress, requests):
    """Derive expected persisted facts independently of the client's read/audit routines."""
    data = {}
    for kind, name in FILES.items():
        doc = json.loads((t.state / name).read_bytes())
        digest, doc["checksum"] = doc["checksum"], ""
        require(sha256(json.dumps(doc, separators=(",", ":")).encode()).hexdigest() == digest, kind)
        data[kind] = doc.pop("data")
        require(doc == dict(version=1, kind=kind, app="Starfall", player="pilot-01", activity="trial-01",
                            checksum=""), doc)
    balance = sum(r["state"] == "claimed" for r in requests)
    require(balance <= 1 and data == dict(credential=credential, progress=progress,
                                         ledger=dict(balance=balance, requests=requests)), data)
    return data["ledger"]


def view(step, state, request="", *, sent=False, stars=False):
    expected = dict(state=state, requestId=request, claimed=state == "claimed", sent=sent, stars=stars)
    require(step["reply"]["view"] == expected and step["sends"] == int(sent), step)


def unchanged(t, action, op=None, request="", *, events=(), **kwargs):
    before = t.steps[-1]["files"]
    step = t.call(action, op, request, **kwargs)
    require(step["files"] == before and step["events"] == list(events), step)
    return step


def interrupted(t, cut, rejected):
    """Both the raw disk frontier and the ordered checkpoint prefix must match."""
    stage = CUTS.index(cut)
    route, gems = (SIX, 6) if rejected else (EIGHT, 8)
    step = t.call("claim", request=FIRST, cut=cut, route=route)
    require(step["events"] == CUTS[:stage + 1], step)
    battle = step["reply"]["battle"]
    require(battle == dict(route=route, won=True, elapsed=25, gems=gems, minimum=8,
                           lives=2 if rejected else 3, shield=not rejected), battle)
    blank, pending = receipt(), receipt("pending", FIRST, gems, 8)
    final = receipt("rejected" if rejected else "claimed", FIRST, gems, 8)
    stored(t, blank if stage == 0 else final if stage == 9 else pending,
           final if stage >= 7 else blank, [] if stage < 3 else [pending if stage < 5 else final])
    return final


def corrupt(t, kind):
    name = FILES[kind]
    before = t.steps[-1]["files"]
    original = (t.path / "shots/killed" / name).read_bytes()
    (t.state / name).write_bytes(original[:len(original) // 2])
    t.record("damaged")
    if kind == "ledger":
        view(unchanged(t, "offline-damaged", "offline"), "pending", FIRST)
    else:
        unchanged(t, "offline-damaged", "offline", error="invalid_" + kind)
    unchanged(t, "recover-damaged", "recover", events=["query"] if kind == "ledger" else [], error="invalid_" + kind)
    unchanged(t, "reinit", "init", error="already_initialized")
    (t.state / name).write_bytes(original)
    require(t.record("restored")["files"] == before, name)


def revert(t, source, action, *kinds):
    for kind in kinds:
        name = FILES[kind]
        (t.state / name).write_bytes((t.path / "shots" / source / name).read_bytes())
    t.record(action)


def stale_copies(t, name):
    before = t.steps[-1]["files"]
    if name == "rollback":
        # An intact empty ledger contradicts both confirmed client copies.
        revert(t, "init", "stale-ledger", "ledger")
        view(unchanged(t, "offline-stale", "offline"), "claimed", FIRST)
        unchanged(t, "reject-stale", "recover", events=["query"], error="invalid_ledger")
        unchanged(t, "click-stale", "claim", SECOND, route=EIGHT, error="invalid_ledger")
        revert(t, "killed", "ledger-restored", "ledger")
        view(unchanged(t, "recheck", "recover", events=["query"]), "claimed", FIRST)
    if name == "rejected":
        # After a successful second flight, restore the first flight's pending request.
        view(unchanged(t, "old-request", "claim", FIRST, route=SIX), "rejected", FIRST)
        revert(t, "killed", "old-client", "credential", "progress")
        view(unchanged(t, "offline-old", "offline"), "pending", FIRST)
        view(unchanged(t, "stale-refusal", "replay", FIRST), "pending", FIRST)
        recheck = t.call("recheck", "recover")
        require(recheck["events"] == ["query", *CUTS[6:]], recheck)
        view(recheck, "claimed", SECOND)
    require(t.steps[-1]["files"] == before, t.steps[-1])


def exercise(t, name):
    view(t.call("init"), "unclaimed")
    stored(t, receipt(), receipt(), [])
    cut = name if name in CUTS else "after-confirm" if name == "rollback" else "after-settle"
    original = interrupted(t, cut, name == "rejected")
    stage = CUTS.index(cut)
    if name.startswith("corrupt-"):
        corrupt(t, name.removeprefix("corrupt-"))
    if name == "rollback":
        revert(t, "init", "rolled-back", "progress")
        stored(t, original, receipt(), [original])

    offline = unchanged(t, "offline")
    if stage == 0:
        view(offline, "unclaimed")
    elif stage < 9:
        view(offline, "pending", FIRST)
        view(unchanged(t, "wrong-reply", "replay", "r-099"), "pending", FIRST)
        view(unchanged(t, "pending-click", "claim", "r-099", route=SIX, minimum=6), "pending", FIRST)
    else:
        view(offline, "claimed", FIRST)

    recovered = t.call("recover")
    history = []
    if stage < 3:
        view(recovered, "unclaimed")
        require(recovered["events"] == (["query", "not-sent"] if stage else ["query"]), recovered)
        stored(t, receipt(), receipt(), [])
    else:
        # Resume at the first replacement not yet committed. A reverted save needs only a save.
        remaining = CUTS[6:8] if name == "rollback" else CUTS[stage + stage % 2:]
        require(recovered["events"] == ["query", *remaining], recovered)
        win = original["state"] == "claimed"
        view(recovered, original["state"], FIRST, stars=win and stage < 9)
        history.append(original)
        stored(t, original, original, history)
        view(unchanged(t, "replay", request=FIRST), original["state"], FIRST)
        if not win:
            unchanged(t, "conflict", "claim", FIRST, route=EIGHT, error="request_conflict")

    if stage < 3 or name == "rejected":
        retry = t.call("new-click", "claim", SECOND, route=EIGHT)
        view(retry, "claimed", SECOND, sent=True, stars=True)
        require(retry["events"] == CUTS, retry)
        history.append(receipt("claimed", SECOND, 8, 8))
    current = history[-1]
    stored(t, current, current, history)
    stale_copies(t, name)
    for label, request in (("duplicate", current["requestId"]), ("late", FIRST), ("unknown", "r-999")):
        view(unchanged(t, label, "replay", request), "claimed", current["requestId"])
    view(unchanged(t, "repeat-click", "claim", "r-003", route=SIX, minimum=6), "claimed", current["requestId"])
    unchanged(t, "other-activity", "offline", activity="trial-02", error="invalid_credential")
    view(unchanged(t, "reopen", "offline"), "claimed", current["requestId"])
    ledger = stored(t, current, current, history)
    sends = sum(step["sends"] for step in t.steps)
    require(sends == len(history), (sends, history))
    return dict(cut=cut, **ledger, sends=sends, queries=sum(step["queries"] for step in t.steps),
                steps=len(t.steps), stepsSha256=sha256((t.path / "steps.jsonl").read_bytes()).hexdigest())


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--dotnet", type=Path, required=True)
    args = parser.parse_args()
    out, dotnet = args.out.resolve(), args.dotnet.resolve(strict=True)
    require(not out.is_relative_to(ROOT) and not out.is_relative_to(dotnet.parent), out)
    out.mkdir(parents=True)
    name, cases = "build", {}
    try:
        command, env = build(dotnet, out)
        for name in [*CUTS, "rollback", "rejected", "corrupt-credential", "corrupt-progress", "corrupt-ledger"]:
            cases[name] = exercise(Trial(out / "cases" / name, command, env), name)
        result = dict(ok=True, mode="local-fixture", presented=False, cases=cases,
                      inputsSha256=sha256((out / "inputs.json").read_bytes()).hexdigest(),
                      worker=sha256(command[1].read_bytes()).hexdigest())
        dump(out / "result.json", result)
        print(f"{len(cases)} isolated child terminations passed. See {out / 'result.json'}")
    except Exception:
        dump(out / "failure.json", dict(case=name, completed=cases, failure=traceback.format_exc()))
        raise


if __name__ == "__main__":
    main()
