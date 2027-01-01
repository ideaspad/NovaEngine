"""Read one protocol-2 command's evidence. This module never opens a control channel.

The application owns its request and its observed before/after values. A command
receipt, a UI caption, a feedback event or a picture alone is not a state change.
"""
from copy import deepcopy
from hashlib import sha256
import json

from agent_protocol import MAX_EVENTS, MAX_U64, digest, require, validate_observation
from nova_observe import integer
from observe_request import IDENTITY, validate_reply


YES, NO, UNKNOWN = "occurred", "not_occurred", "insufficient"
HISTORY = 32
STAGES = ("execution", "down", "up", "hit", "action", "accepted", "request", "effect",
          "feedback", "submitted", "readback", "presented")


class _Gap(Exception):
    """End the proof at the first unavailable or contradictory link."""


def _need(value, reason):
    if not value:
        raise _Gap(reason)


def _bytes(value):
    return json.dumps(value, ensure_ascii=False, allow_nan=False, sort_keys=True,
                      separators=(",", ":")).encode()


def _text(value):
    return type(value) is str and 0 < len(value) <= 256 and value.isprintable() and bool(value.strip())


def _same(a, b):
    return type(a) is type(b) and a == b


def _frame(obs, viewport, event):
    matches = [f for f in obs["frames"] if f.get("viewport") == viewport and
               _same(f.get("frame"), event.get("frame")) and
               _same(f.get("submission"), event.get("submission")) and
               _same(f.get("present"), event.get("present"))]
    _need(len(matches) == 1, "frame_not_unique")
    frame = matches[0]
    _need(all(_same(frame.get(k, obs[k]), obs[k]) for k in (*IDENTITY, "sourceRevision", "sdkId")),
          "frame_binding_changed")
    _need(frame["submitted"] and frame["presented"] and
          integer(frame.get("present"), 1, MAX_U64) and _same(frame["present"], event.get("present")),
          "presentation_unconfirmed")
    return frame


def _current(obs, viewport, receipt):
    # A newer submission invalidates the redraw even when its display failed.
    frames = [f for f in obs["frames"] if f.get("viewport") == viewport and f["submitted"]]
    return bool(frames) and all(integer(f.get("frame"), 1, MAX_U64) and
                                integer(f.get("submission"), 1, MAX_U64) for f in frames) and (
        max(f["frame"] for f in frames) == receipt["frame"] and
        max(f["submission"] for f in frames) == receipt["submission"])


def _point(obs, viewport, event):
    from agent_pick import select
    frame = _frame(obs, viewport, event)
    _need(all(integer(event.get(k), 1, MAX_U64) for k in
              ("pointer", "objectGeneration", "controlGeneration", "surfaceGeneration")),
          "missing_generation")
    _need(_same(frame.get("surfaceGeneration"), event["surfaceGeneration"]), "surface_changed")
    # Re-run the same viewport picker over the exact historical frame at each edge.
    pick = select(dict(obs, frames=[frame]), dict(viewport=viewport, frame=event["frame"],
                  submission=event["submission"], point=event["point"]))
    _need(not set(pick["reasons"]) - {"missing_source", "dynamic_source", "runtime_override",
                                      "missing_layers", "shared_source"}, "unproven_target")
    hit = next(iter(pick["hitStack"]), None)
    _need(hit and hit["input"] == "target" and _text(hit["instance"]) and
          hit["instance"] == event["instance"], "hit_not_confirmed")
    draw = frame["draws"][hit["order"] - 1]
    _need(_same(draw.get("controlGeneration"), event["controlGeneration"]), "control_changed")
    rows = [r for r in obs["instances"] if r.get("id") == hit["instance"]]
    _need(len(rows) == 1 and rows[0]["alive"] is True and
          all(_same(event.get(k), rows[0][k]) for k in ("world", "load", "object", "objectGeneration")),
          "instance_changed")
    return frame


def _chain(obs, req, record, reply, report):
    """Only a linked, game-owned observation of the requested measure proves the effect."""
    from_frame = reply["receipt"]
    viewport, stages = req["viewport"], report["stages"]
    _need(record["viewport"] == viewport and _same(record["viewportId"], from_frame["viewport"]),
          "wrong_viewport")
    _need(record["sdkId"] == obs["sdkId"] and obs["sdkId"] and
          record["sourceRevision"] == obs["sourceRevision"], "revision_changed")
    events = record["events"]
    _need(type(events) is list and len(events) >= 2, "missing_input")
    last_id, last_tick = 0, 0
    for event in events:
        _need(integer(event["id"], last_id + 1) and integer(event["tick"], last_tick),
              "event_order")
        last_id, last_tick = event["id"], event["tick"]
    down, up = events[:2]
    _need(down["kind"] == "down" and up["kind"] == "up", "missing_input")
    for edge in (down, up):
        _point(obs, viewport, edge)
        stages[edge["kind"]] = YES
    keys = ("instance", "world", "load", "object", "objectGeneration", "pointer",
            "controlGeneration", "surfaceGeneration")
    _need(all(_same(down[k], up[k]) for k in keys) and _same(up["capture"], down["id"]),
          "capture_changed")
    _need(all(down[k] <= up[k] <= from_frame[k] for k in ("frame", "submission", "present")),
          "frame_order")
    stages["hit"] = YES
    report["input"] = {"instance": up["instance"], "edges": [
        {k: e[k] for k in ("id", "frame", "submission", "present", "point")} for e in (down, up)]}
    _need(len(events) >= 3, "missing_action")
    action = events[2]
    _need(action["kind"] == "action" and _same(action["release"], up["id"]) and
          action["name"] == req["command"] and action["instance"] == up["instance"], "wrong_action")
    stages["action"] = YES
    _need(len(events) >= 4, "missing_decision")
    decision = events[3]
    _need(decision["kind"] == "decision" and _same(decision["action"], action["id"]) and
          type(decision["accepted"]) is bool, "wrong_decision")
    if not decision["accepted"]:
        _need(len(events) == 4 and not record.get("facts"), "contradictory_rejection")
        stages.update(accepted=NO, request=NO, effect=NO)
        return "game_rejected"
    stages["accepted"] = YES
    _need(len(events) >= 5, "missing_business_request")
    request = events[4]
    _need(request["kind"] == "request" and _same(request["decision"], decision["id"]) and
          all(_text(request[k]) for k in ("requestId", "subject", "measure")), "wrong_request")
    report["business"] = {k: request[k] for k in ("requestId", "subject", "measure")}
    stages["request"] = YES
    _need(len(events) >= 6, "missing_final_state")
    result = events[5]
    _need(result["kind"] == "result" and all(_same(result[k], v) for k, v in report["business"].items()),
          "wrong_business_result")
    # Feedback and gameplay facts are independent. A frame may really contain
    # the feedback event even when the authoritative record never changed.
    _need(len(events) <= 7, "duplicate_effect")
    if len(events) == 7:
        feedback = events[6]
        if (feedback.get("kind") == "feedback" and _same(feedback.get("result"), result["id"])
                and feedback.get("requestId") == request["requestId"]
                and all(_same(feedback.get(k), from_frame[k]) for k in ("frame", "submission", "present"))):
            stages["feedback"] = YES
    _need(integer(request["deadline"], request["tick"]) and result["tick"] <= request["deadline"],
          "result_past_deadline")
    # The notification's own success flag is never evidence. Match it to a
    # separately recorded, versioned game fact from the same immutable receipt.
    facts = record.get("facts", [])
    _need(type(facts) is list and len(facts) == 1, "missing_or_ambiguous_fact")
    fact = facts[0]
    _need(all(_same(fact[k], v) for k, v in report["business"].items()) and
          _same(fact["result"], result["id"]), "unrelated_fact")
    if "moduleSha256" in obs["host"]:
        _need(digest(fact.get("sha256")) and fact["sha256"] != "0" * 64, "missing_witness")
        report["witnessSha256"] = fact["sha256"]
    before, after, target = fact["before"], fact["after"], request["target"]
    _need((integer(target) or _text(target)) and type(before) is type(after) is type(target) and
          before != target and integer(fact["versionBefore"]) and
          integer(fact["versionAfter"], fact["versionBefore"] + int(before != after)), "ambiguous_state")
    report["business"].update(before=before, after=after, target=target,
                              versionBefore=fact["versionBefore"], versionAfter=fact["versionAfter"])
    stages["effect"] = YES if after == target else NO
    if after != target:
        return "false_success" if result.get("reported") is True else "target_not_reached"
    _need(stages["feedback"] == YES, "missing_feedback" if len(events) == 6 else "unrelated_feedback")
    return "confirmed"


def _history(obs, req, evidence, report):
    """Correlate immutable receipts, never advance the command or supply a control request."""
    seq = req["seq"]
    latest = evidence["latestSeq"]
    _need(integer(latest, seq), "unseen_command")
    _need(latest - seq < HISTORY, "history_expired")
    identity = {k: obs[k] for k in IDENTITY}
    previous = original = supplement = None
    lost = False
    stages = report["stages"]
    for row in evidence["rows"]:
        if row in ({"event": "disconnect"}, {"event": "timeout"}):
            lost = True
            continue
        op = row["op"]
        _need(op in ("submit", "execute", "query", "cancel", "capture"), "unknown_operation")
        _need(not lost or op == "query", "query_required_after_loss")
        if previous is not None and not lost:
            _need(previous["role"] == row["role"], "role_changed")
        lost = False
        validate_reply(row, dict(seq=seq, op=op), identity)
        _need(row["result"] == "ok", "history_expired" if row.get("reason") == "history" else "no_receipt")
        _need(row["command"] == req["command"], "command_changed")
        _need(op == "query" or row["role"] == "control", "control_required")
        phase = row["phase"]
        if previous is not None:
            was = previous["phase"]
            _need(phase == was or was == "queued" or (was == "running" and phase == "done"),
                  "history_regressed")
        previous = row
        if phase != "done":
            continue
        frozen = _bytes([row[k] for k in ("command", "state", "receipt")])
        _need(original is None or original == frozen, "receipt_changed")
        original = frozen
        frame = row["receipt"]
        module = obs["host"].get("moduleSha256")
        if module is not None:
            _need(frame["applicationBuild"] == module, "business_module_changed")
        report["original"] = frame
        report["receiptDigest"] = sha256(frozen).hexdigest()
        if row["capture"] is not None:
            capture = row["capture"]
            if supplement is None:
                _need(row["role"] == "control" and evidence.get("supportsCapture") is True
                      and evidence.get("faulted") is False,
                      "capture_unavailable")
                _need(_current(obs, req["viewport"], frame), "capture_expired")
                supplement = _bytes(capture)
                report["supplement"] = capture
            _need(supplement == _bytes(capture), "supplement_changed")
        elif supplement is not None and op == "query":
            raise _Gap("supplement_lost")
    if lost or previous is None or previous["phase"] in ("running", "queued"):
        report["lookup"] = dict(op="query", seq=seq, **identity)
        raise _Gap("query_original")
    if previous["phase"] == "cancelled":
        _need(previous["reason"] in ("disconnected", "cancelled"), "unclear_cancellation")
        stages.update(execution=NO, effect=NO)
        return None
    _need(original is not None, "unconfirmed_execution")
    stages["execution"] = YES
    return previous


def _evaluate(obs, req, evidence, report):
    _need(obs is not None and obs["host"].get("presentation") == "device", "presentation_unavailable")
    _need(evidence.get("schema") == "nova.outcome.events.v1", "missing_history")
    rows = evidence["rows"]
    _need(type(rows) is list, "missing_history")
    _need(len(_bytes(evidence)) <= req.get("maxBytes", MAX_EVENTS), "byte_limit")
    count = len(rows)
    for row in rows:
        if type(row.get("state")) is dict and "outcome" in row["state"]:
            record = row["state"]["outcome"]
            count += len(record["events"]) + len(record.get("facts", []))
    _need(count <= req.get("maxEvents", 128), "event_limit")
    reply = _history(obs, req, evidence, report)
    if reply is None:
        report.update(status=NO, reason="cancelled_before_execution")
        return
    stages = report["stages"]
    original = reply["receipt"]
    frame = report.get("supplement", original)
    stages["submitted"] = YES
    stages["readback"] = YES if frame["readback"] == "available" else NO
    record = reply["state"].get("outcome")
    _need(type(record) is dict, "missing_business_trace")
    _need(_same(record["seq"], req["seq"]) and record["command"] == req["command"], "wrong_trace")
    display_gap = None
    try:
        _frame(obs, req["viewport"], frame)
        stages["presented"] = YES
    except _Gap as exc:
        display_gap = exc
    reason = _chain(obs, req, record, reply, report)
    if display_gap is not None:
        raise display_gap
    if stages["readback"] != YES:
        report["captureEligible"] = (_current(obs, req["viewport"], original) and
                                     reply["role"] == "control" and evidence.get("supportsCapture") is True
                                     and evidence.get("faulted") is False)
        raise _Gap("readback_failed")
    report.update(status=stages["effect"], reason=reason)


def trace(observation, request, events):
    """Validate a bounded recording. Missing evidence never becomes permission to replay."""
    require(type(request) is dict and
            request.keys() <= {"seq", "command", "viewport", "maxBytes", "maxEvents"} and
            integer(request.get("seq"), 1) and _text(request.get("command")) and _text(request.get("viewport"))
            and integer(request.get("maxEvents", 128), 1, 1024)
            and integer(request.get("maxBytes", MAX_EVENTS), 1, MAX_EVENTS), "invalid_trace_request")
    if observation is not None:
        validate_observation(observation)
    result = dict(schema="nova.outcome.v1", seq=request["seq"], commandName=request["command"],
                  viewport=request["viewport"], replay=False, captureEligible=False, status=UNKNOWN,
                  stages=dict.fromkeys(STAGES, UNKNOWN))
    try:
        _evaluate(observation, request, events, result)
    except _Gap as exc:
        result["reason"] = str(exc)
    except (AttributeError, IndexError, KeyError, TypeError, ValueError, OverflowError, RecursionError):
        result["reason"] = "invalid_evidence"
    return deepcopy(result)
