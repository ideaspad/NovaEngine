"""Reconstruct expected journal bytes independently from the labelled interruption."""
from __future__ import annotations

import json
import re
from uuid import UUID

from capture import BOOT, CUTS, HERE, SOURCES, archive, digest, instrument, parse, read, require


def guid(value):
    require(type(value) is str and str(UUID(value)) == value and UUID(value).int, "invalid identifier")
    return UUID(value)


def journal(generation, ready, attempt, *, rejected=False):
    row = dict(Generation=generation, Current=None, Previous=None, Ready=None, Attempt=None, Quarantined=[])
    if rejected:
        row["Quarantined"] = [ready["Manifest"]]
    elif generation == 3:
        row["Current"] = ready
    else:
        row["Ready"] = ready
        if generation == 2:
            row["Attempt"] = attempt
    return json.dumps(row, separators=(",", ":")).encode()


def state_files(folder, cut, slot, attempt, fresh):
    step, side = cut.split("-")
    target = ("ready", "attempt", "confirm").index(step) + 1
    old = target - 1 if side == "before" else target
    raw = {}
    if side == "before":
        partial = list((folder / "paused").glob("*.next"))
        require(len(partial) == 1 and re.fullmatch(step + r"-[a-f0-9]{32}\.next", partial[0].name),
                "missing flushed change")
        raw[partial[0].name] = journal(target, slot, attempt)
    pending = dict(raw)
    if old:
        pending["selection.json"] = journal(old, slot, attempt)
    assert_bytes(folder / "paused", pending)
    prior = guid(attempt if attempt else slot["Id"]).bytes_le
    assert_bytes(folder / "killed", {**pending, "writer.lock": prior})
    final = dict(raw)
    recovered = cut in ("attempt-before", "attempt-after", "confirm-before")
    if recovered:
        final["selection.json"] = journal(old + 1, slot, attempt, rejected=True)
        final["writer.lock"] = bytes(16)
    elif cut == "ready-before":
        final["writer.lock"] = prior
    else:
        final["selection.json"] = journal(3, slot, attempt)
        final["writer.lock"] = guid(fresh).bytes_le if cut == "ready-after" else prior
    for phase in ("first", "second"):
        assert_bytes(folder / phase, final)
    return old, final


def assert_bytes(path, expected):
    require(archive.inventory(path) == {key: archive.sha(value) for key, value in expected.items()},
            "mismatched persisted state: " + path.name)


def observations(folder, cut, inputs):
    process = parse(read(folder / "processes.json"))
    require(type(process) is list and len(process) == 3, "missing process")
    streams = []
    last = 0
    for phase, event, code in zip((cut, "first", "second"), process, (1, 0, 0), strict=True):
        response = parse(read(folder / (phase + ".json")))
        require(type(event["pid"]) is int and event["pid"] > 0 and event["pid"] == response["pid"]
                and type(event["exit"]) is int and event["exit"] == code
                and type(event["start"]) is int and type(event["end"]) is int
                and last < event["start"] < event["end"] and (folder / (phase + ".err")).stat().st_size == 0,
                "process did not exit as expected")
        last = event["end"]
        streams.append(response)
    stop, first, second = streams
    require(stop["cut"] == cut and stop["generation"] == CUTS.index(cut) // 2 + 1, "wrong interruption point")
    slot = dict(Id=stop["slot"], Manifest=inputs["files"]["manifest.json"])
    storage_id = guid(slot["Id"])
    attempt = stop["attempt"]
    if cut.startswith("ready-"):
        require(attempt is None, "early attempt")
    else:
        require(guid(attempt) != storage_id, "slot reused for attempt")
    before, expected = state_files(folder, cut, slot, attempt, first["attempt"])
    final = parse(expected["selection.json"]) if "selection.json" in expected else None
    version = "B" if cut in ("ready-after", "confirm-after") else "A"
    blocked = bool(final and final["Quarantined"])
    for n, actual in enumerate((first, second)):
        fresh = n == 0 and cut == "ready-after"
        generation = 2 if fresh else final["Generation"] if final else 0
        require(actual["version"] == version and actual["hostPin"] == inputs["host"]
                and actual["pin"] == (slot["Manifest"] if version == "B" else inputs["original"])
                and actual["module"] == (inputs["files"]["Game.Business.dll"] if version == "B" else inputs["module"])
                and actual["reason"] == ("unconfirmed" if n == 0 and blocked else None)
                and type(actual["generation"]) is int and actual["generation"] == generation
                and actual["cpuConfirm"] is fresh
                and (guid(actual["attempt"]) != storage_id if fresh else actual["attempt"] is None),
                "unexpected recovery choice")
    store = folder / "save/business" / inputs["baseline"]
    current = {key: archive.sha(value) for key, value in expected.items()}
    current.update({storage_id.hex + "/" + k: v for k, v in inputs["files"].items()})
    require(archive.inventory(store) == current, "slot or journal changed after reopening")
    require(archive.inventory(folder / "save") == {"business/" + inputs["baseline"] + "/" + k: v
                                                   for k, v in current.items()}, "unexpected side effect")
    return dict(before=before, after=final["Generation"] if final else 0, version=version, quarantined=blocked,
                filesPin=archive.sha(archive.canonical(archive.inventory(folder))))


def evidence(out, inputs, public_pin):
    work = out / "work"
    original = {name: digest(BOOT / name) for name in SOURCES}
    require(read(work / "BusinessStore.cs") == instrument(read(BOOT / "BusinessStore.cs"))
            and digest(work / "BusinessFormat.cs") == original["BusinessFormat.cs"], "different test selector")
    for name in ("Probe.cs", "Probe.csproj"):
        require(digest(work / name) == digest(HERE / name), "different probe source")
    records = {}
    for label, (_, _, _, item) in inputs.items():
        records[label] = dict(inputs=item, cuts={cut: observations(out / label / cut, cut, item) for cut in CUTS})
    return dict(schema="nova.desktop.store-cuts.v1", scope="CPU-only", publicPin=public_pin, original=original,
                probePin=digest(work / "compiled/cut/StoreCut.dll"), hookedPin=digest(work / "BusinessStore.cs"),
                driver={n: digest(HERE / n) for n in ("run.py", "capture.py", "audit.py", "Probe.cs", "Probe.csproj")},
                records=records)
