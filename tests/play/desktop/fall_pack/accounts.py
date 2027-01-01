"""Read-only Starfall receipt witnesses. The player owns every file in the live save."""
from hashlib import sha256
import json
from pathlib import Path
import re
from time import monotonic


BOOKS = {"ledger": "ledger", "credential": "client", "progress": "client"}
TIMES = ("initial", "before", "after", "retry")
EMPTY = dict(requestId="", won=False, crystals=0, minimum=0, state="unclaimed")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def compact(document):
    return json.dumps(document, separators=(",", ":"), allow_nan=False).encode()


def sha(raw):
    return sha256(raw).hexdigest()


def ticket(request_id, gems, minimum):
    require(isinstance(request_id, str) and re.fullmatch("[0-9a-f]{32}", request_id), "bad request id")
    return dict(requestId=request_id, won=True, crystals=gems, minimum=minimum,
                state="claimed" if gems >= minimum else "rejected")


def expected(kind, requests):
    last = requests[-1] if requests else EMPTY
    data = dict(balance=int(last["state"] == "claimed"), requests=requests) if kind == "ledger" else last
    doc = dict(version=1, kind=kind, app="starfall", player="local", activity="flight", data=data, checksum="")
    doc["checksum"] = sha(compact(doc))
    return compact(doc)


def _read(path):
    require(path.resolve(strict=True) == path and path.is_file() and 0 < path.stat().st_size <= 1 << 20,
            f"invalid receipt file {path.name}")
    return path.read_bytes()


def take(save, work, label):
    """Record the three raw documents at a stable point outside the button handler."""
    sample = {"start": monotonic(), "pins": {}}
    for kind, parent in BOOKS.items():
        raw = _read(save / "badge" / parent / (kind + ".json"))
        with (work / f"{label}-{kind}.json").open("xb") as stream:
            stream.write(raw)
        sample["pins"][kind] = sha(raw)
    sample["end"] = monotonic()
    return sample


def check_documents(documents, prior, gems, minimum, *, submitted):
    """Compute expected bytes independently, borrowing only the newly allocated request ID."""
    requests = list(prior)
    if submitted:
        rows = json.loads(documents["ledger"])["data"]["requests"]
        require(isinstance(rows, list) and len(rows) == len(prior) + 1, "wrong number of requests")
        identifier = rows[-1]["requestId"]
        require(all(row["requestId"] != identifier for row in prior), "recycled request id")
        requests.append(ticket(identifier, gems, minimum))
    for kind in BOOKS:
        require(documents[kind] == expected(kind, requests), f"unexpected {kind} or checksum")
    return requests


def audit(work: Path, observations, frames, taps, end, prior, gems, version):
    """An unowned victory creates one request. A refusal is durable and permits a new victory."""
    won = gems >= 6
    result = "won" if won else "lost"
    windows = (
        (frames["hangar"]["time"], taps["launch"]["down"]),
        (frames[result]["time"], taps["claim" if won else "play-again"]["down"]),
        (frames["owned" if won else result]["time"], taps["play-again"]["down"]),
        (frames["retry"]["time"], end),
    )
    require(list(observations) == list(TIMES), "incomplete receipt timeline")
    claimed = bool(prior) and prior[-1]["state"] == "claimed"
    minimum = 6 if version == "A" else 8
    previous = 0.
    current = prior
    for label, (start, stop) in zip(TIMES, windows, strict=True):
        observation = observations[label]
        require(max(previous, start) <= observation["start"] <= observation["end"] <= stop,
                f"invalid receipt time at {label}")
        previous = observation["end"]
        raw = {kind: _read(work / f"{label}-{kind}.json") for kind in BOOKS}
        require({kind: sha(data) for kind, data in raw.items()} == observation["pins"], "changed receipt")
        current = check_documents(raw, current, gems, minimum,
                                  submitted=label == "after" and won and not claimed)
    return current
