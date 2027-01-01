"""Bind one local application's window and journal recording to protocol 2.

The host publishes its own ordered logical interaction regions. They are
neither an alpha mask nor a pixel comparison. Independent observers retain
the source material for each reported fact. Nothing here drives the game.
"""
from base64 import b64decode, b64encode
from copy import deepcopy
from hashlib import sha256
import json
from struct import pack

from agent_pick import validate
from agent_protocol import (IDENTITY, MAX_OBSERVATION, MAX_U64, SCHEMA, VERSIONS, digest,
                            require, validate_observation)
from nova_observe import integer
from observe_request import validate_reply


class Gap(ValueError):
    """A missing or inconsistent observation cannot support an inference."""


def _need(ok, reason):
    if not ok:
        raise Gap(reason)


def _bytes(value):
    return json.dumps(value, sort_keys=True, allow_nan=False, ensure_ascii=False,
                      separators=(",", ":")).encode()


def _text(value):
    return type(value) is str and 0 < len(value) <= 256 and value.isprintable() and value.strip()


def _one(values, reason):
    result = list(values)
    _need(len(result) == 1, reason)
    return result[0]


def slice_capture(capture, first, last):
    """Keep the original logical frame numbers and only exchanges made in this interval."""
    require(integer(first, 1) and integer(last, first, first + 63), "invalid_frame_range")
    frames = [f for f in capture["frames"] if first <= f["number"] <= last]
    require([f["number"] for f in frames] == list(range(first, last + 1)), "missing_frame")
    return deepcopy(dict(start=capture["start"], frames=frames,
                         queries=[q for q in capture.get("queries", []) if first <= q["after"] <= last],
                         facts=[f for f in capture.get("facts", []) if first <= f["frame"] <= last]))


def bind(project, capture):
    """Check the installation and session header before inspecting any evidence."""
    require(type(capture) is dict and type(capture.get("start")) is dict, "invalid_capture")
    require(type(project.get("desktop")) is dict, "desktop_required")
    start = capture["start"]
    desktop = project["desktop"]
    host = desktop["host"]
    require(start.get("ok") is True and type(start.get("host")) is dict, "invalid_start")
    require(start["profile"] == "preview" and start["application"] == desktop["application"]
            and start["version"] == desktop["version"], "application_mismatch")
    for field in ("assembly", "kind", "presentation", "sha256", "moduleSha256",
                  "manifestSha256", "baselineSha256", "imagePins"):
        require(start["host"].get(field) == host[field], "host_mismatch", field)
    require(host["presentation"] == "device" and host["manifestSha256"] == project["buildId"],
            "host_unbound")
    versions = {k: project[k] for k in VERSIONS}
    require(type(start.get("discovery")) is dict, "missing_discovery")
    for key, value in versions.items():
        require(digest(value) and start["discovery"].get(key) == value,
                "version_mismatch", key)
    identity = start["identity"]
    require(identity["session"] == start["session"] and identity["runtimeId"] == start["pid"]
            and identity["buildId"] == versions["buildId"]
            and identity["contentRevision"] == versions["contentRevision"], "identity_mismatch")
    for key in ("logicalWidth", "logicalHeight", "width", "height", "divisor"):
        require(integer(start[key], 1), "invalid_viewport", key)
    for key in ("phaseX", "phaseY"):
        require(integer(start[key], 0, start["divisor"] - 1), "invalid_viewport", key)
    require(start["width"] * start["divisor"] == start["logicalWidth"]
            and start["height"] * start["divisor"] == start["logicalHeight"], "invalid_viewport")
    return validate_observation(dict(schema=SCHEMA, host=host, **versions,
                                     **{k: identity[k] for k in IDENTITY},
                                     instances=[], instancesComplete=True, frames=[]))


def _check_step(obs, step, previous):
    number, receipt, gpu = step["number"], step["receipt"], step["gpu"]
    _need(integer(number, 1) and integer(step["frame"], number, number)
          and step["ok"] is True and step["session"] == obs["session"], "unrelated_step")
    _need(integer(step["clock"], 0, MAX_U64) and integer(step["elapsed"], 0, 500_000_000)
          and integer(step["cancelCount"], 0, MAX_U64) and integer(step["latestSeq"]), "invalid_clock")
    if previous is not None:
        _need(number == previous["number"] + 1 and
              step["clock"] == previous["clock"] + step["elapsed"] and
              step["cancelCount"] >= previous["cancelCount"], "frame_order")
        _need(receipt["completion"] > previous["receipt"]["completion"]
              and all(receipt[k] == previous["receipt"][k] for k in ("device", "epoch")), "target_changed")
        _need(step["latestSeq"] == previous["latestSeq"] + bool(step["history"]), "sequence_changed")
    _need(all(integer(receipt[k], 1, MAX_U64) for k in ("frame", "device", "epoch", "completion"))
          and integer(receipt["submitted"], 1, 1) and integer(receipt["presented"], 1, 1)
          and integer(receipt["readback"], 0, 1), "presentation_unconfirmed")
    _need(_bytes(gpu) == _bytes(dict(receipt, readback=1)), "gpu_mismatch")
    _need(type(step["rows"]) is list and integer(receipt["records"], 1, 128)
          and len(step["rows"]) == receipt["records"] * 10
          and all(integer(v, 0, 0xffffffff) for v in step["rows"]), "invalid_draws")
    _need(step["imagePins"] == obs["host"]["imagePins"] and step["contentRevision"] == obs["contentRevision"] and
          step["observation"]["state"]["revision"] == obs["contentRevision"], "revision_changed")
    _need(type(step["history"]) is list and len(step["history"]) <= 3
          and bool(step["history"]) == (step["observation"].get("decision") is not None),
          "decision_history_mismatch")


def _window(project, capture):
    obs = bind(project, capture)
    frames = capture["frames"]
    require(type(frames) is list and 1 <= len(frames) <= 64 and
            type(capture.get("queries", [])) is list and len(capture.get("queries", [])) <= 128
            and type(capture.get("facts", [])) is list and len(capture.get("facts", [])) <= 64
            and len(_bytes(capture)) <= MAX_OBSERVATION, "capture_limit")
    previous = None
    for step in frames:
        _check_step(obs, step, previous)
        previous = step
    return obs


def _instance(game, target):
    world, load, token = game["world"], game["load"], target["id"]
    generation = target["generation"]
    _need(all(integer(v, 1, MAX_U64) for v in (world, load, generation)) and _text(token),
          "invalid_target")
    key = f"{world}/{load}/{generation}/{token}"
    row = dict(id=key, world=str(world), load=str(load), object=token,
               objectGeneration=generation, alive=True)
    source = target.get("source")
    if source is not None:
        _need(type(source) is dict, "invalid_target_source")
        for field in ("address", "layers", "runtime", "runtimeOverride", "dynamic"):
            row[field] = source[field]
    return row


def _stamp(step):
    return dict(frame=step["number"], submission=step["receipt"]["completion"],
                present=step["receipt"]["completion"])


def _view(obs, start, step, *, bind=False):
    # These unit-opacity rectangles describe the submitted interaction layer,
    # not texel coverage. Only the host's measured bounds are selectable.
    bounds = [0, 0, start["logicalWidth"], start["logicalHeight"]]
    game = step["observation"]
    _need(type(game["targets"]) is list and len(game["targets"]) <= 128, "target_limit")
    instances, draws = [], []
    for target in game["targets"]:
        item = _instance(game, target)
        instances.append(item)
        draws.append(dict(instance=item["id"], objectGeneration=item["objectGeneration"],
                          controlGeneration=target["generation"], rect=[0, 0, target["width"], target["height"]],
                          clips=[bounds], transform=[1, 0, 0, 1, target["x"], target["y"]],
                          input="target", opacity=1, basis="interaction"))
    if bind:
        obs["instances"] = instances
    obs["frames"].append(dict(**_stamp(step), bounds=bounds, viewport="main",
                              submitted=True, presented=True, surfaceGeneration=step["cancelCount"] + 1,
                              draws=draws))


def observe(project, capture):
    """Return a snapshot of the last visible interaction layer in this continuous clip."""
    result = _window(project, capture)
    _view(result, capture["start"], capture["frames"][-1], bind=True)
    return deepcopy(validate(validate_observation(result)))


def _input(start, step):
    edges = step["edges"]
    _need(type(edges) is list and len(edges) <= 2 and type(step["held"]) is bool, "ambiguous_input")
    for edge in edges:
        _need(integer(edge["kind"], 2, 3) and integer(edge["code"], 1, 1)
              and edge["hasPosition"] is True and edge["injected"] is False
              and integer(edge["x"], 0, start["logicalWidth"] - 1)
              and integer(edge["y"], 0, start["logicalHeight"] - 1), "invalid_input")
    if "clientMouse" in step or "mouse" in step:
        if not edges:
            _need(step["clientMouse"] is None and step["mouse"] is None, "missing_input")
        else:
            kind, x, y = step["clientMouse"]
            _need(integer(x, 0, start["width"] - 1) and integer(y, 0, start["height"] - 1)
                  and [e["kind"] for e in edges] == {"down": [2], "up": [3], "click": [2, 3]}.get(kind),
                  "wrong_mouse")
            lx, ly = x * start["divisor"] + start["phaseX"], y * start["divisor"] + start["phaseY"]
            _need(tuple(step["mouse"]) == (kind, lx, ly)
                  and all((edge["x"], edge["y"]) == (lx, ly) for edge in edges), "wrong_client_position")
    return edges


def _gesture(start, frames, index, decision):
    # An edge is dispatched against the *previous* displayed layout. Never
    # re-hit-test against the layout produced by the action itself.
    release = frames[index]
    edges = _input(start, release)
    _need(edges and edges[-1]["kind"] == 3 and not release["held"], "missing_release")
    down = index
    if len(edges) == 1:
        down -= 1
        while down >= 0 and not frames[down]["edges"]:
            down -= 1
    _need(down >= 1, "missing_input_frame")
    first = _input(start, frames[down])
    _need(len(first) == (2 if down == index else 1) and first[0]["kind"] == 2
          and not frames[down - 1]["held"] and all(f["held"] for f in frames[down:index]),
          "missing_press")
    _need(frames[down - 1]["cancelCount"] == release["cancelCount"], "capture_lost")
    events = []
    source = None
    for tick, edge in ((down, first[0]), (index, edges[-1])):
        shown = frames[tick - 1]
        game = shown["observation"]
        target = _one((t for t in game["targets"] if t["id"] == decision["target"]), "target_not_unique")
        _need(target["action"] == decision["action"], "target_action_changed")
        if events:
            _need(_bytes(target.get("source")) == source, "source_changed")
        source = _bytes(target.get("source"))
        item = _instance(game, target)
        events.append(dict(id=len(events) + 1, tick=frames[tick]["number"],
                           kind="up" if events else "down", pointer=edge["code"],
                           surfaceGeneration=shown["cancelCount"] + 1,
                           controlGeneration=target["generation"], point=[edge["x"], edge["y"]],
                           instance=item["id"], **_stamp(shown),
                           **{k: item[k] for k in ("world", "load", "object", "objectGeneration")}))
    events[-1]["capture"] = events[0]["id"]
    return down, events


def _document(fact):
    # Evidence travels inline. Never follow a pathname from a recording or
    # treat a logged digest without its bytes as an available witness.
    value = fact.get("document64")
    _need(value is not None, "missing_document")
    limit = 256 * 1024
    _need(type(value) is str and 0 < len(value) <= 4 * ((limit + 2) // 3), "invalid_document")
    try:
        raw = b64decode(value, validate=True)
    except ValueError as error:
        raise Gap("invalid_document") from error
    _need(0 < len(raw) <= limit and b64encode(raw).decode("ascii") == value, "invalid_document")
    _need(sha256(raw).hexdigest() == fact.get("sha256"), "document_mismatch")


def witness_digest(start, frames, fact):
    """Bind an independently verified fact to the original recording.

    Producers use the unsliced recording and their own checked fact. A digest
    computed from the clip under review cannot serve as the external pin.
    Retrieving an old command or a supplementary image adds no new game frame.
    """
    fields = {"seq", "session", "frame", "through", "requestId", "measure",
              "before", "after", "target", "feedback", "sha256"}
    _need(type(fact) is dict and fields <= fact.keys() <= fields | {"document64"}
          and all(integer(fact[k], 1) for k in ("seq", "frame"))
          and integer(fact["through"], fact["frame"], fact["frame"] + 63)
          and all(integer(fact[k]) for k in ("before", "after", "target"))
          and all(_text(fact[k]) for k in ("session", "requestId", "measure"))
          and type(fact["feedback"]) is bool and digest(fact["sha256"])
          and fact["sha256"] != "0" * 64, "unrelated_fact")
    _need(type(start) is dict and type(start.get("identity")) is dict
          and type(start.get("discovery")) is dict, "invalid_witness_origin")
    identity, versions = start["identity"], start["discovery"]
    _need(all(digest(versions.get(k)) for k in VERSIONS)
          and all(identity.get(k) == versions[k] for k in ("buildId", "contentRevision"))
          and all(integer(identity.get(k), 1, MAX_U64) for k in IDENTITY[1:])
          and identity.get("session") == start.get("session") == fact["session"],
          "invalid_witness_origin")
    first, last = fact["frame"], fact["through"]
    _need(type(frames) is list and all(type(f) is dict and integer(f.get("number"), 1)
                                       for f in frames), "invalid_witness_frames")
    span = [f for f in frames if first <= f["number"] <= last]
    _need(len(span) == last - first + 1 and
          all(f["number"] == i and integer(f.get("frame"), i, i) and f.get("session") == fact["session"]
              for i, f in enumerate(span, first)), "invalid_witness_frames")
    rows = span[0].get("history")
    _need(type(rows) is list and rows and type(rows[0]) is dict
          and integer(rows[0].get("seq"), fact["seq"], fact["seq"])
          and rows[0].get("session") == fact["session"] and rows[0].get("buildId") == versions["buildId"]
          and _text(rows[0].get("command")), "invalid_witness_command")
    # The raw document is checked separately. Bind its byte digest, every
    # declared result field, and the full original frames including command
    # rows, rendering receipts, screen pins, inputs and intermediate states.
    return sha256(_bytes(dict(schema="nova.outcome.witness.v1", start=start,
                              command=rows[0]["command"], frames=span,
                              fact={k: fact[k] for k in fields}))).hexdigest()


def _result(game, events, capture, index, seq, witness_pin):
    release = capture["frames"][index]
    current = release["number"]
    decision = game["decision"]
    accepted = decision["accepted"]
    _need(type(accepted) is bool and type(decision["feedback"]) is bool, "unknown_decision")
    events.extend([
        dict(id=3, tick=current, kind="action", instance=events[-1]["instance"],
             release=2, name=decision["action"]),
        dict(id=4, tick=current, kind="decision", action=3, accepted=accepted, reason=decision["reason"]),
    ])
    candidates = capture.get("facts", [])
    _need(all(type(f) is dict and integer(f.get("seq"), 1) for f in candidates), "unrelated_fact")
    matching = [f for f in candidates if f["seq"] == seq]
    before = capture["frames"][index - 1]["observation"]
    measure = decision["measure"]
    _need(_text(measure) and type(decision["reason"]) is str and (accepted or _text(decision["reason"]))
          and all(game[k] == before[k] for k in ("world", "load")), "unrelated_decision")
    for entry, field in ((before, "before"), (game, "after")):
        seen = entry["state"]["measures"][measure]
        _need(integer(seen) and integer(decision[field]) and seen == decision[field], "state_mismatch")
    if not accepted:
        _need(not matching and decision["before"] == decision["after"], "contradictory_rejection")
        return []

    _need(_text(decision["request"]), "missing_request")
    subject = f'{game["world"]}/{game["load"]}/{decision["target"]}'
    identity = dict(requestId=decision["request"], subject=subject, measure=measure)
    request = dict(id=5, tick=current, kind="request", decision=4, deadline=current, target=None, **identity)
    events.extend([request, dict(id=6, tick=current, kind="result", reported=True, **identity)])
    if decision["feedback"]:
        events.append(dict(id=7, tick=current, kind="feedback", result=6,
                           requestId=identity["requestId"], **_stamp(release)))
    # Do not materialize a fact from the decision. The order and existence of
    # the decision are proven above; an independent witness can contradict it.
    if not matching:
        return []
    fact = _one(matching, "ambiguous_fact")
    _document(fact)
    _need(integer(fact["seq"], 1) and fact["session"] == release["session"]
          and fact["requestId"] == identity["requestId"] and fact["measure"] == measure
          and integer(fact["frame"], current, current)
          and integer(fact["through"], current, capture["frames"][-1]["number"])
          and digest(fact["sha256"]) and fact["sha256"] != "0" * 64
          and all(integer(fact[k]) for k in ("target", "before", "after"))
          and fact["before"] == decision["before"] != fact["target"]
          and type(fact["feedback"]) is bool, "unrelated_fact")
    # Refuse a later attempt as confirmation of this request. Other measures
    # can change between the command and the final observed outcome.
    for following in capture["frames"][index + 1:]:
        if following["number"] > fact["through"]:
            break
        later = following["observation"]
        other = later.get("decision")
        _need(all(later[k] == game[k] for k in ("world", "load"))
              and (not other or other["measure"] != measure or not other["accepted"])
              and later["state"]["measures"][measure] == decision["after"], "result_superseded")
    if fact["after"] == fact["target"]:
        _need(fact["after"] == decision["after"], "state_mismatch")
    _need(witness_pin is not None, "witness_pin_required")
    _need(digest(witness_pin) and
          witness_digest(capture["start"], capture["frames"], fact) == witness_pin, "witness_mismatch")
    request["target"] = fact["target"]
    if not fact["feedback"] and events[-1]["kind"] == "feedback":
        events.pop()
    return [dict(result=6, before=fact["before"], after=fact["after"],
                 versionBefore=current - 1, versionAfter=fact["through"],
                 sha256=fact["sha256"], **identity)]


def _check_receipt(obs, start, release, row):
    receipt, shown = row["receipt"], release["receipt"]
    words = release["rows"]
    draw_pin = sha256(pack(f"<{len(words)}I", *words)).hexdigest()
    expected = dict(applicationBuild=obs["host"]["moduleSha256"], gameFrames=release["number"],
                    width=start["logicalWidth"], height=start["logicalHeight"], viewport=1,
                    target=1, targetGeneration=obs["mountGeneration"], records=shown["records"],
                    tags=words[7::10], drawSha256=draw_pin, device=shown["device"], epoch=shown["epoch"],
                    value=shown["completion"], **_stamp(release))
    _need(all(_bytes(receipt[k]) == _bytes(v) for k, v in expected.items()), "receipt_mismatch")
    if receipt["readback"] == "available":
        _need(digest(receipt["sha256"]) and shown["readback"] == 1
              and release.get("sha256") in (None, receipt["sha256"]), "capture_changed")
    else:
        _need(receipt["sha256"] is None and release.get("sha256") is None, "conflicting_readback")
    if row["capture"] is not None:
        _need(digest(row["capture"]["sha256"]) and row["capture"]["drawSha256"] == draw_pin,
              "capture_changed")
    _need(_bytes(row["state"]) == _bytes(release["observation"]), "decision_changed")


def _journal(capture, seq):
    frames = capture["frames"]
    matches = [i for i, f in enumerate(frames) if f["latestSeq"] == seq and f["history"]]
    index = next(iter(matches), None)
    rows = deepcopy(frames[index]["history"]) if index is not None else []
    first = at = frames[0]["number"]
    captured = False
    for exchange in capture.get("queries", []):
        _need(integer(exchange["after"], at, frames[-1]["number"]), "query_order")
        at = exchange["after"]
        reply = exchange["reply"]
        _need(exchange["session"] == capture["start"]["session"] and
              exchange["op"] in ("query", "capture") and reply["op"] == exchange["op"]
              and integer(exchange["seq"], 1) and exchange["seq"] == reply["seq"]
              and exchange["latestSeq"] == frames[at - first]["latestSeq"], "query_mismatch")
        if exchange["seq"] == seq:
            _need(index is None or at >= first + index, "query_before_action")
            if reply.get("capture") is not None and not captured and index is not None:
                _need(at == first + index and exchange["op"] == "capture", "capture_expired")
                captured = True
            rows.append(deepcopy(reply))
    # A cached supplement must be checked against the instant it was first
    # obtained. The newest sequence still bounds lookup of the original.
    cursor = frames[index] if captured else frames[-1]
    return index, cursor, dict(schema="nova.outcome.events.v1", latestSeq=frames[-1]["latestSeq"], rows=rows,
                               supportsCapture=cursor.get("supportsCapture") is True,
                               faulted=cursor.get("faulted") is not False)


def _convert(obs, capture, query, witness_pin):
    start, frames = capture["start"], capture["frames"]
    seq, command = query["seq"], query["command"]
    index, cursor, evidence = _journal(capture, seq)
    current = frames[-1]
    if index is None or evidence["latestSeq"] - seq >= 32:
        _view(obs, start, current, bind=True)
        # A query alone never imports a new outcome object from outside this
        # recording. Let the protocol judge expiry and cancellation.
        _need(evidence["latestSeq"] - seq >= 32 or
              not any(row.get("phase") == "done" for row in evidence["rows"]), "missing_action_frame")
        return evidence

    release = frames[index]
    game = release["observation"]
    _need(command == game["decision"]["action"], "wrong_action")
    down, events = _gesture(start, frames, index, game["decision"])
    # Use the instance generation actually held at release, not whatever is
    # currently alive. A successful action can itself retire the control.
    for pos in sorted({down - 1, index - 1, index, cursor["number"] - frames[0]["number"]}):
        _view(obs, start, frames[pos], bind=pos == index - 1)
    completed = []
    for row in evidence["rows"]:
        if row in ({"event": "disconnect"}, {"event": "timeout"}):
            continue
        try:
            validate_reply(row, dict(seq=seq, op=row["op"]), start["identity"])
        except ValueError as error:
            raise Gap("invalid_history") from error
        if row["phase"] == "done":
            _check_receipt(obs, start, release, row)
            pin = sha256(_bytes([row[k] for k in ("command", "state", "receipt")])).hexdigest()
            _need(evidence.setdefault("originalDigest", pin) == pin, "receipt_changed")
            completed.append(row)
            if row["capture"] is not None:
                _need(cursor is release, "capture_expired")
                # This is still one logical frame. The untouched initial
                # presentation and failed readback remain in row.receipt.
                obs["frames"][-1]["present"] = row["capture"]["present"]
    facts = _result(game, events, capture, index, seq, witness_pin)
    record = dict(seq=seq, command=command, viewport="main", viewportId=1,
                  sdkId=obs["sdkId"], sourceRevision=obs["sourceRevision"], events=events, facts=facts)
    for row in completed:
        row["state"]["outcome"] = deepcopy(record)
    return evidence


def convert(project, capture, query, *, witness_pin=None):
    """Match business facts only against a pin supplied outside the capture."""
    require(type(query) is dict and {"seq", "command", "viewport"} <= query.keys()
            <= {"seq", "command", "viewport", "maxEvents", "maxBytes"}
            and integer(query["seq"], 1) and _text(query["command"]) and _text(query["viewport"]),
            "invalid_trace_request")
    try:
        obs = _window(project, capture)
        evidence = _convert(obs, capture, query, witness_pin)
        return deepcopy(validate(validate_observation(obs))), evidence, deepcopy(query)
    except (KeyError, TypeError, IndexError, AttributeError) as error:
        raise Gap("incomplete_capture") from error
