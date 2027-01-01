"""Check process returns, journal bytes, permits, drafts and independent diagnostics."""
from __future__ import annotations

from datetime import datetime
import json
import re
from uuid import UUID

from store_cut.capture import archive, parse, read, require

# Each row specifies what the faulting process may return and what the next selection must do.
# Never infer a selection from the presence or absence of a health file.
#                           choice at fault, error, journal at fault, first cold generation, first reason
EXPECTED = {
    "attempt-lock":                ("A", None,                           1, 2, "unconfirmed"),
    "attempt-before-write":        ("A", None,                           2, 2, None),
    "attempt-before-move-locked":  (None, "sharing_violation",           1, 2, "unconfirmed"),
    "attempt-after-move":          (None, "attempt_unknown",             2, 3, "unconfirmed"),
    "attempt-after-move-locked":   (None, "sharing_violation",           2, 3, "unconfirmed"),
    "confirm-after-move":          ("B", "simulated-confirm-after-move", 3, 3, None),
    "health-write":                ("B", "sharing_violation",            3, 3, None),
    "health-move":                 ("B", "access_denied",                3, 3, None),
}
PHASES = ("stage", "fault", "first", "second")
HEALTH = ("health-write", "health-move")
INSTALLED = ("attempt-lock", *HEALTH)


def encode(row):
    return json.dumps(row, separators=(",", ":"), allow_nan=False).encode()


def uuid(value):
    require(type(value) is str and str(UUID(value)) == value and UUID(value).int != 0, "invalid identifier")
    return UUID(value)


def journal(slot, token, generation, rejected=False):
    ready = None if rejected or generation == 3 else slot
    return encode(dict(Generation=generation, Current=slot if not rejected and generation == 3 else None,
                       Previous=None, Ready=ready, Attempt=token if ready and generation == 2 else None,
                       Quarantined=[slot["Manifest"]] if rejected else []))


def processes(folder):
    history = parse(read(folder / "processes.json"))
    require(type(history) is list and len(history) == len(PHASES), "wrong process count")
    events = {}
    end = 0
    for phase, process in zip(PHASES, history, strict=True):
        actual = parse(read(folder / (phase + ".json")))
        require(all(type(process[key]) is int for key in ("pid", "exit", "start", "end"))
                and process["pid"] == actual["pid"] > 0 and type(actual["pid"]) is int
                and end < process["start"] < process["end"] and process["exit"] == 0
                and (folder / (phase + ".err")).stat().st_size == 0, "unexpected process result")
        end = process["end"]
        events[phase] = actual
    return events


def choice(pins, version, generation, *, token=None, reason=None):
    if version is None:
        return None
    return dict(version=version, generation=generation, reason=reason, attempt=token,
                pin=pins["original"] if version == "A" else pins["files"]["manifest.json"],
                module=pins["module"] if version == "A" else pins["files"]["Game.Business.dll"])


def check_event(actual, pins, mode, selected, error=None, injected=None):
    installed = mode in (*INSTALLED, "stage", "read", "health-retry")
    loaded = mode in (*HEALTH, "health-retry")
    expected = dict(pid=actual["pid"], cpuOnly=True, hostPin=pins["host"], mode=mode, installed=installed,
                    blocked=mode in INSTALLED or mode.endswith("-locked"), loaded=loaded, choice=selected,
                    reached=None if installed else mode.removesuffix("-locked"), tokenAtFault=injected,
                    error=error, entry="Project.Game" if loaded else None, retry="health_invalid" if loaded else None)
    require(archive.canonical(actual) == archive.canonical(expected), "unexpected process outcome: " + mode)


def diagnostic(raw, label, pins, event):
    data = parse(raw)
    start, confirm = data["startUtc"], data["confirmUtc"]
    require(start.endswith("Z") and confirm.endswith("Z")
            and datetime.fromisoformat(start) <= datetime.fromisoformat(confirm), "invalid diagnostic time")
    game, profile = label.lower().split("-")
    expected = dict(schema="nova.business.health.v1", pid=event["pid"], startUtc=start, confirmUtc=confirm,
                    application=game, profile=profile, moduleSha256=pins["files"]["Game.Business.dll"],
                    manifestSha256=pins["files"]["manifest.json"], baselineSha256=pins["baseline"],
                    version="B", submission=2**64 - 1, entry="Project.Game",
                    generation=event["choice"]["generation"], attempt=event["choice"]["attempt"], recovery=None)
    require(raw == encode(expected), "unexpected CPU diagnostic")
    return archive.sha(raw)


def draft(root, step):
    found = list(root.glob(step + "-*.next"))
    require(len(found) == 1 and re.fullmatch(step + r"-[a-f0-9]{32}\.next", found[0].name), "missing draft")
    return found[0]


def observations(folder, label, case, pins):
    version, error, durable, final, reason = EXPECTED[case]
    files = archive.inventory(folder)
    events = processes(folder)
    prefix = "business/" + pins["baseline"] + "/"
    store = folder / "fault" / prefix
    fault = events["fault"]
    slot = parse(read(folder / "stage" / prefix / "selection.json"))["Ready"]
    slot_id = uuid(slot["Id"])
    require(slot == dict(Id=str(slot_id), Manifest=pins["files"]["manifest.json"]), "wrong staged slot")
    if case == "attempt-lock":
        token = parse(read(draft(store, "attempt")))["Attempt"]
    elif version == "B":
        token = fault["choice"]["attempt"]
    else:
        token = fault["tokenAtFault"]
    attempt = uuid(token)
    require(attempt != slot_id, "reused slot id")

    check_event(events["stage"], pins, "stage", None)
    selected = choice(pins, version, 2 if version == "B" else durable,
                      token=token if version == "B" else None, reason="attempt_write" if version == "A" else None)
    check_event(fault, pins, case, selected, error,
                token if case.startswith("attempt-") and case != "attempt-lock" else None)
    cold = "B" if version == "B" else "A"
    first = "health-retry" if case in HEALTH else "read"
    check_event(events["first"], pins, first, choice(pins, cold, final, reason=reason))
    check_event(events["second"], pins, "read", choice(pins, cold, final))

    def snapshot(phase, generation, permit, *, rejected=False, drafts=None, health=None):
        payload = {"selection.json": journal(slot, token, generation, rejected), "writer.lock": permit}
        payload.update(drafts or {})
        expected = {prefix + key: archive.sha(data) for key, data in payload.items()}
        expected.update({prefix + slot_id.hex + "/" + name: pin for name, pin in pins["files"].items()})
        expected.update({"business/" + key: value for key, value in (health or {}).items()})
        actual = {k.removeprefix(phase + "/"): v for k, v in files.items() if k.startswith(phase + "/")}
        require(actual == expected, "unexpected durable state: " + phase)

    snapshot("stage", 1, slot_id.bytes_le)
    drafts = {}
    if case in ("attempt-lock", "attempt-before-move-locked"):
        drafts[draft(store, "attempt").name] = journal(slot, token, 2)
    if case == "attempt-lock":
        drafts[draft(store, "quarantine").name] = journal(slot, token, 2, rejected=True)
    stopped, recovered = {}, {}
    if case in HEALTH:
        empty = archive.sha(b"")
        stopped["health.lock"] = empty
        if case == "health-write":
            stopped["health-00.next"] = empty
        else:
            stopped["health-00.json"] = empty
            pending = read(folder / "fault/business/health-00.next")
            stopped["health-00.next"] = diagnostic(pending, label, pins, fault)
        written = read(folder / "first/business/health-00.json")
        recovered["health-00.json"] = diagnostic(written, label, pins, events["first"])
        recovered["health.lock"] = archive.sha(b"\0")
    snapshot("fault", durable, bytes(16) if version == "A" else attempt.bytes_le,
             rejected=case == "attempt-before-write", drafts=drafts, health=stopped)
    for phase in ("first", "save"):
        snapshot(phase, final, bytes(16) if cold == "A" else attempt.bytes_le,
                 rejected=cold == "A", drafts=drafts, health=recovered)
    return dict(installed=case in INSTALLED, selected=version, error=error, durable=durable,
                cold=cold, final=final, reason=reason, filesPin=archive.sha(archive.canonical(files)))
