"""PLTRACE-02. One externally authorized placement field in a presented preview.

The caller supplies the verified project/selection adapter, a separate project
grant and an independent approval of a specific review. No observation or
operation receipt confers write permission. Nothing here drives a running game.
"""
from contextlib import ExitStack
from copy import deepcopy
from hashlib import sha256
from pathlib import Path
import sys

_TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(_TOOLS / name) for name in ("qa_cli", "asset_baker", "binding_generator")]
try:
    import agent_protocol as protocol
    import agent_project
    from inspect_impact import ADDRESS, revision, same
    from nova_baker import edit_transaction as tx, placement_edit, placement_patch, windows_commit as win
    from nova_baker.asset_impact import analyze_source
finally:
    del sys.path[:3]


GRANT = "nova.agent.grant.v1"
ACTION = "agent-edit.v1:"


def _require(condition, code, path=""):
    if not condition:
        raise tx.TransactionError(code, path)


def _keys(value, names, code, path):
    _require(type(value) is dict and value.keys() == set(names), code, path)


def _request(request):
    _require(type(request) is dict, "invalid_request")
    extras = {"set": ("expected", "value"), "restore": ("expected",), "undo": ("operation", "inverse")}
    op = request.get("op")
    _require(type(op) is str and op in extras, "invalid_operation", "op")
    _keys(request, ("op", "selection", "scope", "address", *extras[op]), "invalid_request", "request")
    _keys(request["address"], ADDRESS, "invalid_address", "address")
    _require(request["scope"] in ("source", "instance"), "invalid_scope", "scope")
    _require(type(request["selection"]) is dict, "invalid_selection", "selection")
    if op == "set":
        _require(type(request["value"]) in (int, float), "invalid_field_value", "value")
    return deepcopy(request)


def _input(stack, root, path, limit, error):
    """Keep the final handles open through the transaction, including its last move."""
    try:
        absolute = Path(path).absolute()
        parent, _ = win._root(stack, absolute.parent)
        source = parent / absolute.name
        _require(not source.is_relative_to(root) and ":" not in source.name, error, source)
        handle = win._lock(stack, source)
        data, pin = protocol.read_json(source, limit=limit)
        return data, dict(win._identity(handle), path=str(source), size=source.stat().st_size, sha256=pin)
    except (OSError, TypeError, ValueError) as exc:
        if isinstance(exc, win.CommitError) and exc.code == "usn_unavailable":
            raise tx.TransactionError(exc.code, path) from exc
        raise tx.TransactionError(error, path) from exc


def _authorize(stack, source, request, observation, grant, grant_pin):
    _require(grant is not None and protocol.digest(grant_pin), "grant_required", "grant")
    record, version = _input(stack, source.root, grant, protocol.MAX_REQUEST, "grant_revoked")
    _require(version["sha256"] == grant_pin, "grant_revoked", grant)
    _keys(record, ("schema", "actor", "project", "observationPin", "address", "scope", "permissions"),
          "grant_denied", "grant")
    actor = record["actor"]
    _require(record["schema"] == GRANT and type(actor) is str and 0 < len(actor) <= 128
             and actor.strip() == actor and actor.isprintable(), "grant_denied", "actor")
    _require(type(record["project"]) is str and Path(record["project"]) == source.root,
             "grant_denied", "project")
    _require(record["permissions"] == ["editSource"] and record["scope"] == request["scope"]
             and same(record["address"], request["address"]), "grant_denied", "address")
    _require(observation is not None, "observation_required")
    obs, capture = _input(stack, source.root, observation, protocol.MAX_OBSERVATION, "stale_observation")
    _require(record["observationPin"] == capture["sha256"], "stale_observation", observation)
    protocol.validate_observation(obs)
    _require(obs.get("hostClosed", False) is False, "stale_observation", "hostClosed")
    _require(obs["sourceRevision"] == source.digest and obs["contentRevision"] == revision(source.files),
             "stale", "sourceRevision")
    _require(obs.get("instancesComplete") is True, "incomplete_instances", "instancesComplete")
    return obs, dict(actor=actor, grant=version, observation=capture, permissions=record["permissions"])


def _selection(source, request, obs, select):
    pick = select(source, obs, request["selection"])
    if pick.get("status") != "selected":
        reasons = pick.get("reasons") or ["selection_refused"]
        raise tx.TransactionError(reasons[0], "selection")
    address, selected = request["address"], pick["selected"]
    _require(same(address, pick["address"]) and same(address, selected["address"]),
             "target_mismatch", "address")
    frames = [f for f in obs["frames"] if f["presented"] and f["viewport"] == pick["viewport"]]
    _require(frames and pick["frame"] == max(f["frame"] for f in frames)
             and sum((f["frame"], f["submission"]) == (pick["frame"], pick["submission"])
                     for f in frames) == 1, "stale_observation", "frame")

    # The spelling of a field may be an alias. It cannot hide another live
    # instance of this same stable field from the authorization boundary.
    members = [row for row in obs["instances"] if row.get("alive") is True
               and type(row.get("address")) is dict
               and all(row["address"].get(k) == address[k] for k in ADDRESS if k != "field")]
    ids = [row["id"] for row in members]
    _require(len(ids) == len(set(ids)) and sorted(ids) == sorted(pick["shared"])
             and any(same(row, selected) for row in members), "incomplete_instances", "instances")
    for row in members:
        _require(row.get("runtimeOverride") is False and row.get("dynamic") is False, "masked", "runtime")
    agent_project.validate_instances(source, members)
    identity = {k: obs[k] for k in (*protocol.IDENTITY, *protocol.VERSIONS, "host")}
    instances = [{k: row[k] for k in ("id", "world", "load", "object", "objectGeneration")}
                 for row in members]
    keys = {row["id"]: win._pin([identity, row["world"], row["load"], row["object"], row["objectGeneration"]])
            for row in instances}
    live = placement_edit.LiveSelection(keys[selected["id"]], tuple(keys.values()), request["scope"])
    placement_edit.validate_live(live)
    frame = {k: pick[k] for k in ("viewport", "frame", "submission", "point")}
    return dict(**identity, **frame, selected=selected["id"], instances=instances, shared=sorted(ids),
                layers=selected["layers"], runtime=selected["runtime"], hostBound=pick.get("hostBound", False))


def _check(stack, source, request, observation, grant, grant_pin, select):
    obs, authority = _authorize(stack, source, request, observation, grant, grant_pin)
    frame = _selection(source, request, obs, select)
    return dict(authority=authority, frame=frame)


def status(project, operation):
    """The only retry path. Never read a new grant or dispatch an edit."""
    _require(protocol.digest(operation), "invalid_operation", "operation")
    return tx.query(project, operation)


def _undo(source, request, name):
    """Only the byte-exact inverse committed by a prior agent edit can be proposed."""
    operation, inverse = request["operation"], request["inverse"]
    receipt = status(source.root, operation)
    _require(receipt["state"] == "committed" and not receipt["recovered"]
             and receipt["after"] == source.digest, "stale", "operation")
    _keys(inverse, ("review", "proof"), "invalid_inverse", "inverse")
    review, proof = inverse["review"], inverse["proof"]
    _require(type(review) is dict and win._pin(review) == operation
             and review.get("requireRecheck") is True and review.get("action") == ACTION + win._pin(proof),
             "invalid_inverse", "operation")
    _keys(proof, ("address", "scope", "context", "before", "patch"), "invalid_inverse", "proof")
    current = source.files[name]
    _require(same(proof["address"], request["address"]) and proof["scope"] == request["scope"]
             and review["writeSet"] == {name: sha256(current).hexdigest()}, "invalid_inverse", name)
    patch = proof["patch"]
    start, end = patch["start"], patch["end"]
    _require(patch["file"] == name and type(start) is int and type(end) is int
             and 0 <= start <= end <= len(current), "invalid_inverse", name)
    prior = current[:start] + patch["replacement"].encode() + current[end:]
    _require(sha256(prior).hexdigest() == proof["before"], "invalid_inverse", name)
    return source.files | {name: prior}, patch


def _patch(source, request, name):
    if request["op"] == "undo":
        return _undo(source, request, name)
    params = dict(expected=request["expected"])
    planner = placement_edit.restore_candidate
    if request["op"] == "set":
        params["raw_value"] = win._encode(request["value"])
        planner = placement_patch.plan_patch
    candidate, edit = planner(source.files, request["address"], **params)
    return candidate, {k: edit[k] for k in ("file", "start", "end", "replacement")}


def _summary(facts):
    return dict(effective=facts["authored"], authoredText=facts["authoredText"], runtime=facts["runtime"],
                overrideExists=facts["override"]["supplied"], layer=facts["layer"], layers=facts["layers"])


def _prepare(project, request, observation, grant, grant_pin, select):
    request = _request(request)
    source = tx.snapshot(project)
    address = request["address"]
    facts = analyze_source(source.files, address)
    _require({"read", "update", "prefab"} <= set(facts["permissions"]), "read_only", "address.field")
    _require(facts["references"]["placement"] == 1, "shared_placement", "address.placements")
    with ExitStack() as stack:
        checks = _check(stack, source, request, observation, grant, grant_pin, select)

    name = facts["override"]["file"]
    candidate, change = _patch(source, request, name)
    after = analyze_source(candidate, address)
    details = dict(**checks, op=request["op"], scope=request["scope"], address=address,
                   target=facts["override"], before=_summary(facts), after=_summary(after),
                   readSet=source.versions, change=change, references=facts["references"],
                   dynamicUsers="unknown", reload=dict(mode="explicit_reopen", automatic=False,
                                                      progressLoss="unsaved_instance_state"))
    raw = source.files[name]
    start, end = change["start"], change["end"]
    patch = dict(file=name, start=start, end=start + len(change["replacement"].encode()),
                 replacement=raw[start:end].decode())
    proof = dict(address=address, scope=request["scope"], context=win._pin([request, details]),
                 before=sha256(raw).hexdigest(), patch=patch)

    def validate(proposed):
        _require(proposed == _patch(source, request, name)[0], "unexpected_edit", name)

    proposal = tx.plan(source, {name: candidate[name]}, action=ACTION + win._pin(proof),
                       validate=validate, require_recheck=True)
    undo = dict(op="undo", operation=proposal.digest, selection=request["selection"], address=address,
                scope=request["scope"], inverse=dict(review=proposal.review, proof=proof))
    report = dict(plan=dict(**proposal.review, digest=proposal.digest, **details),
                  snapshot=source.digest, committed=False, undo=undo)

    def recheck(locks):
        latest = _check(locks, source, request, observation, grant, grant_pin, select)
        _require(same(latest["authority"]["grant"], checks["authority"]["grant"]), "grant_revoked", grant)
        _require(same(latest, checks), "stale_observation", observation)

    return proposal, report, recheck


def plan(project, request, *, observation, grant, grant_pin, select):
    """Return a validated in-memory candidate. The caller obtains approval separately."""
    return _prepare(project, request, observation, grant, grant_pin, select)[1]


def commit(project, request, *, observation, grant, grant_pin, select, approved):
    """Recreate the review, recheck the live evidence under lock and verify disk readback."""
    _require(protocol.digest(approved), "approval_required")
    _require(status(project, approved)["state"] == "missing", "already_submitted", "operation")
    proposal, report, recheck = _prepare(project, request, observation, grant, grant_pin, select)
    with ExitStack() as locks:
        after = tx.commit(proposal, approved=approved, recheck=lambda: recheck(locks))
        try:
            current = tx.snapshot(project)
            receipt = status(project, approved)
            _require(current.digest == after.digest and current.files == proposal.before.files | proposal.updates
                     and receipt["state"] == "committed" and not receipt["recovered"]
                     and receipt["after"] == after.digest, "readback_mismatch")
            actual = _summary(analyze_source(current.files, report["plan"]["address"]))
            _require(same(actual, report["plan"]["after"]), "readback_mismatch")
        except (OSError, ValueError) as exc:
            # The operation may already be durable. Preserve its number so a
            # caller can inspect the receipt without issuing the edit again.
            raise tx.TransactionError("readback_failed", paths=proposal.updates, operation=approved) from exc
        return dict(report, committed=True, snapshot=after.digest, receipt=receipt, readback=actual)
