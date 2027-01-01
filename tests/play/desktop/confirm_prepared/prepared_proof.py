"""Reconstruct the canonical selection and all private files independently of the C# probe."""
import json
import re
from uuid import UUID

from store_cut.capture import archive, parse, read, require

CUTS = ("confirm-before", "confirm-after")
FAILED = ("write-failure", "denied", "occupied")
FALLBACK = ("corrupt", "missing", *FAILED)
REJECTED = ("stale", "revoked", "changed")
CASES = ("reuse", *FALLBACK, "discard", *REJECTED, "error-before", "error-after", *CUTS)
COMMITTED = ("reuse", *FALLBACK, "error-after", "confirm-after")


def guid(value):
    parsed = UUID(value)
    require(parsed.int and str(parsed) == value, "invalid id")
    return parsed


def records(slot, attempt):
    def journal(current=None, ready=None, token=None, denied=False):
        return json.dumps(dict(Generation=2 if token else 3, Current=current, Previous=None, Ready=ready,
                               Attempt=token, Quarantined=[slot["Manifest"]] if denied else []),
                          separators=(",", ":")).encode()
    return journal(ready=slot, token=attempt), journal(current=slot), journal(denied=True)


def sequence(case, events):
    require(case in CASES and isinstance(events, list) and events
            and all(isinstance(item, dict) and isinstance(item.get("file"), str) for item in events),
            "missing preparation")
    name = events[0]["file"]
    marks = [("occupied" if case == "occupied" else "prepare", name)]
    if case not in FAILED:
        marks.append(("prepared", name))
    target = name
    if case in FALLBACK:
        require(len(events) > len(marks), "no fallback write")
        target = events[len(marks)]["file"]
        require(target != name, "fallback reused a bad path")
        marks.extend((("write", target), ("flushed", target)))
    if case not in (*REJECTED, "discard"):
        marks.append(("before", target))
        if case not in ("error-before", "confirm-before"):
            marks.append(("after", target))
    require(all(re.fullmatch(r"confirm-[0-9a-f]{32}\.next", path) for path in (name, target))
            and events == [dict(point=point, file=path) for point, path in marks],
            "invalid flush, retry or publication sequence")
    return name


def check_files(folder, expected):
    require(archive.inventory(folder) == {name: archive.sha(data) for name, data in expected.items()},
            "unexpected files in " + str(folder))


def processes(folder, case):
    log = parse(read(folder / "processes.json"))
    require(len(log) == 3, "incomplete run")
    previous = 0
    responses = []
    for name, item in zip((case, "first", "second"), log, strict=True):
        response = parse(read(folder / (name + ".json")))
        require(type(item["pid"]) is int and item["pid"] > 0 and response["pid"] == item["pid"]
                and type(item["exit"]) is int and item["exit"] == int(name in CUTS)
                and type(item["start"]) is int and type(item["end"]) is int
                and previous < item["start"] < item["end"] and not (folder / (name + ".err")).read_bytes(),
                "process did not reach expected boundary")
        previous = item["end"]
        responses.append(response)
    return responses


def review(folder, case, pins):
    event, first, second = processes(folder, case)
    error = {"stale": "stale_health", "revoked": "stale_health", "changed": "candidate_changed",
             "error-before": "injected_before", "error-after": "injected_after"}.get(case)
    require(event["cut"] == case and event["candidatePin"] == pins["files"]["manifest.json"]
            and event["error"] == error, "wrong attempted package or outcome")
    slot = dict(Id=event["slot"], Manifest=event["candidatePin"])
    attempt = event["attempt"]
    require(guid(slot["Id"]) != guid(attempt), "attempt reused slot")
    draft = sequence(case, event["events"])
    before, after, isolated = records(slot, attempt)
    permit = guid(attempt).bytes_le
    initial = {"selection.json": before, "writer.lock": permit}
    quarantined = {"selection.json": isolated, "writer.lock": bytes(16)}
    confirmed = {"selection.json": after, "writer.lock": permit}
    private = {draft: b"*"} if case == "occupied" else {} if case in FAILED else {draft: after}
    check_files(folder / "attempted", initial)
    check_files(folder / "prepared", initial | private)
    if case == "corrupt":
        private = {draft: after.replace(b'"Generation":3', b'"Generation":4', 1)}
    elif case == "missing":
        private = {}
    if case == "revoked":
        initial["writer.lock"] = bytes(16)
    if case == "stale":
        initial = quarantined
    if case == "changed":
        require((folder / "candidate-extra").read_bytes() == b"", "missing candidate fault")
    check_files(folder / "pending", initial | private)
    published = case in COMMITTED
    residual = private if case in ("occupied", "error-before", "confirm-before") else {}
    finished = (confirmed if published else initial) | residual
    if case in CUTS:
        check_files(folder / "paused", {k: v for k, v in finished.items() if k != "writer.lock"})
        check_files(folder / "killed", finished)
    else:
        check_files(folder / "completed", finished | (private if case in (*REJECTED, "discard") else {}))
        check_files(folder / case, finished)
    final = (confirmed if published else quarantined) | residual
    for stage, row in (("first", first), ("second", second)):
        check_files(folder / stage, final)
        reason = "unconfirmed" if stage == "first" and not published and case != "stale" else None
        require(row["pin"] == (slot["Manifest"] if published else pins["original"])
                and row["Generation"] == 3 and row["Reason"] == reason and row["events"] == [],
                "unexpected cold selection or new preparation")
    store = {k: archive.sha(v) for k, v in final.items()}
    store.update({guid(slot["Id"]).hex + "/" + k: v for k, v in pins["files"].items()})
    require(archive.inventory(folder / "save") == {"business/" + pins["baseline"] + "/" + k: v
                                                   for k, v in store.items()}, "unexpected save side effect")
    return dict(draft=draft, committed=published, recovery="B" if published else "A", error=error,
                evidencePin=archive.sha(archive.canonical(archive.inventory(folder))))
