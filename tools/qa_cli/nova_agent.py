"""Local Nova development queries and separately approved placement edits.

discover --project DIR [--observation CAPTURE]
inspect  --project DIR --request ADDRESS [--observation CAPTURE]
select   --project DIR --observation CAPTURE --request POINT
trace    --project DIR --observation CAPTURE --request QUERY --events EVIDENCE
trace    --project DIR --manifest-pin SHA256 --capture RECORD --capture-pin SHA256
         --request QUERY [--witness-pin SHA256]
plan     --project DIR --observation CAPTURE --request EDIT --grant GRANT --grant-pin SHA256
commit   (same as plan) --approve PLAN_DIGEST
status   --project DIR --request OPERATION

All inputs are local JSON files. No operation starts a host, sends input,
reloads a game or retries a write. Exit 3 means refused or missing evidence.
For a business fact, supply --witness-pin from the independent verifier.
The clip and query never supply that digest.
"""
import argparse
from functools import partial
import json
from pathlib import Path
import re
import sys

TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(TOOLS / folder) for folder in ("qa_cli", "asset_baker", "binding_generator")]
import agent_protocol as protocol
from agent_protocol import ProtocolError, digest, read_json, require


class _Parser(argparse.ArgumentParser):
    def error(self, message):
        raise ProtocolError("invalid_arguments", message)


class _Once(argparse.Action):
    def __call__(self, parser, args, value, option_string=None):
        if getattr(args, self.dest) is not None or not value.strip():
            parser.error("expected one value for " + option_string)
        setattr(args, self.dest, value)


def _arguments(argv):
    parser = _Parser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                     allow_abbrev=False)
    parser.add_argument("command", choices=("discover", "inspect", "select", "trace",
                                            "plan", "commit", "status"))
    for option in ("project", "observation", "observation-pin", "request", "events",
                   "events-pin", "grant", "grant-pin", "approve", "manifest-pin", "capture", "capture-pin",
                   "witness-pin"):
        parser.add_argument("--" + option, action=_Once, required=option == "project")
    args = parser.parse_args(argv)
    for key in ("project", "observation", "request", "events", "grant", "capture"):
        value = getattr(args, key)
        if value is not None:
            path = Path(value).absolute()
            require(not path.drive.startswith(("\\", "/")), "invalid_path", key)
            setattr(args, key, path)
    cmd = args.command
    require((cmd == "discover") == (args.request is None), "invalid_arguments", "--request")
    if args.manifest_pin is not None:
        require(cmd != "status" and digest(args.manifest_pin), "invalid_arguments", "--manifest-pin")
    if args.capture is not None:
        require(cmd in ("discover", "select", "inspect", "trace") and
                args.observation is None and args.events is None, "invalid_arguments", "--capture")
    if args.capture_pin is not None:
        require(args.capture is not None and digest(args.capture_pin), "invalid_arguments", "--capture-pin")
    if args.witness_pin is not None:
        require(cmd == "trace" and args.capture is not None and digest(args.witness_pin),
                "invalid_arguments", "--witness-pin")
    if cmd in ("select", "trace", "plan", "commit"):
        require(args.observation is not None or args.capture is not None, "observation_required")
    if cmd == "status":
        require(args.observation is None, "invalid_arguments", "--observation")
    if args.observation_pin is not None:
        require(args.observation is not None and digest(args.observation_pin),
                "invalid_arguments", "--observation-pin")
    require((cmd == "trace" and args.capture is None) == (args.events is not None), "invalid_arguments", "--events")
    require(args.events_pin is None or args.events is not None and digest(args.events_pin),
            "invalid_arguments", "--events-pin")
    if cmd in ("plan", "commit"):
        require(args.grant is not None and digest(args.grant_pin), "grant_required")
    else:
        require(args.grant is None and args.grant_pin is None, "invalid_arguments", "--grant")
    if cmd == "commit":
        require(digest(args.approve), "approval_required")
    else:
        require(args.approve is None, "invalid_arguments", "--approve")
    return args


def _discover(snapshot, observation, authoring_pin, manifest_pin=None):
    import agent_project

    project = agent_project.discover(snapshot.root, observation, snapshot=snapshot, manifest_pin=manifest_pin)
    if authoring_pin is not None and project["sdkId"] is not None:
        actual = project.get("desktop", {}).get("authoringId", project["sdkId"])
        require(actual == authoring_pin, "authoring_mismatch", "sdkId")
    return project


def select(snapshot, observation, request, *, authoring_pin=None, manifest_pin=None, editing=False):
    """Shared viewport and CLI path. Always rebind the original frame to this project."""
    import agent_pick
    import agent_project

    project = _discover(snapshot, observation, authoring_pin, manifest_pin)
    if editing and "desktop" in project:
        require(project["hostBound"], "manifest_pin_required")
    result = agent_pick.select(observation, request)
    if result["status"] == "selected":
        result.update(agent_project.inspect(snapshot, result["address"]))
    for key in (*protocol.IDENTITY, *protocol.VERSIONS, "host", "hostBound", "sessionPin",
                "mode", "capabilities", "permissions"):
        result[key] = project.get(key)
    return result


def _edit(args, request):
    import agent_edit

    # Grant verification, capture pinning and a fresh selection at commit
    # belong to the transaction, including when invoked without this CLI.
    if args.observation_pin is not None:
        try:
            grant, _ = read_json(args.grant, pin=args.grant_pin, limit=protocol.MAX_REQUEST)
        except (ValueError, OSError) as error:
            raise ProtocolError("grant_revoked", args.grant) from error
        require(grant.get("observationPin") == args.observation_pin, "stale_observation")
    options = dict(observation=args.observation, grant=args.grant, grant_pin=args.grant_pin,
                   select=partial(select, authoring_pin=args.authoring_pin, manifest_pin=args.manifest_pin,
                                  editing=True))
    if args.command == "plan":
        return agent_edit.plan(args.project, request, **options)
    return agent_edit.commit(args.project, request, approved=args.approve, **options)


def _capture_trace(args, request, snapshot, project, capture, pin):
    """Desktop outcomes use the producer's original record, never independent synthetic event inputs."""
    import agent_frames
    import agent_outcome

    reason = None
    host_bound = False
    if not project["desktop"]["manifestPinned"]:
        reason = "manifest_pin_required"
    elif args.capture_pin is None:
        reason = "capture_pin_required"
    elif project["sourceRevision"] is None:
        reason = "source_identity_unavailable"
    else:
        # Failure to prove an action does not erase the identity of a valid
        # capture header. Check it separately from the per-command evidence.
        agent_frames.bind(project, capture)
        host_bound = True
        try:
            obs, events, query = agent_frames.convert(project, capture, request, witness_pin=args.witness_pin)
            bound = _discover(snapshot, obs, args.authoring_pin, args.manifest_pin)
            require(bound["hostBound"], "host_unbound")
            result = agent_outcome.trace(obs, query, events)
            result["sourceReceiptDigest"] = events.get("originalDigest")
        except agent_frames.Gap as gap:
            reason = str(gap)
    if reason is not None:
        result = agent_outcome.trace(None, request, {})
        result["reason"] = reason
    result.update(hostBound=host_bound, manifestPin=project["buildId"],
                  manifestPinned=args.manifest_pin is not None, moduleSha256=project["desktop"]["host"]["moduleSha256"],
                  witnessPin=args.witness_pin,
                  capturePin=pin, capturePinned=args.capture_pin is not None, observationPin=pin,
                  observationPinned=args.capture_pin is not None, eventsPin=pin, eventsPinned=args.capture_pin is not None)
    if host_bound:
        result["origin"] = dict(application=project["desktop"]["application"],
                                version=project["desktop"]["version"],
                                **{k: project[k] for k in protocol.VERSIONS},
                                **{k: capture["start"]["identity"][k] for k in protocol.IDENTITY})
    return result


def _query(args, request):
    import agent_project

    observation, pin = None, None
    if args.observation is not None:
        observation, pin = read_json(args.observation, pin=args.observation_pin)
    snapshot = agent_project.snapshot(args.project)
    if args.capture is not None:
        import agent_frames

        project = _discover(snapshot, None, args.authoring_pin, args.manifest_pin)
        require("desktop" in project, "desktop_required")
        capture, pin = read_json(args.capture, pin=args.capture_pin)
        if args.command == "trace":
            return _capture_trace(args, request, snapshot, project, capture, pin)
        observation = agent_frames.observe(project, capture)
    if args.command == "select":
        result = select(snapshot, observation, request, authoring_pin=args.authoring_pin,
                        manifest_pin=args.manifest_pin)
    else:
        project = _discover(snapshot, observation, args.authoring_pin, args.manifest_pin)
        if args.command == "discover":
            result = project
            if args.capture is not None:
                result["observation"] = observation
        elif args.command == "inspect":
            require(request.keys() in ({"address"}, {"op", "address"})
                    and request.get("op", "inspect") == "inspect", "invalid_request", "address")
            result = agent_project.inspect(snapshot, request["address"])
            for key in (*protocol.VERSIONS, "mode", "hostBound", "sessionPin"):
                result[key] = project.get(key)
        else:
            import agent_outcome
            events, event_pin = read_json(args.events, pin=args.events_pin, limit=protocol.MAX_EVENTS)
            bound = project["hostBound"] and "desktop" not in project
            # An assembly outside the installed client is useful for preview
            # tests, but cannot attest to the outcome of a delivered build.
            result = agent_outcome.trace(observation if bound else None, request, events)
            if not bound:
                result["reason"] = "capture_required" if "desktop" in project else "host_unbound"
            result.update(eventsPin=event_pin, eventsPinned=args.events_pin is not None, hostBound=bound)
    result.update(observationPin=pin, observationPinned=args.observation_pin is not None or args.capture_pin is not None)
    if args.capture is not None:
        result.update(capturePin=pin, capturePinned=args.capture_pin is not None)
    return result


def _execute(args):
    request = None
    if args.request is not None:
        request, _ = read_json(args.request, limit=protocol.MAX_REQUEST, exact=True)
    if args.command in ("plan", "commit"):
        return _edit(args, request)
    if args.command == "status":
        import agent_edit
        require(request.keys() == {"operation"} and digest(request["operation"]),
                "invalid_request", "operation")
        return dict(receipt=agent_edit.status(args.project, request["operation"]))
    return _query(args, request)


def main(argv=None, *, installation=None):
    command = None
    try:
        args = _arguments(argv)
        args.authoring_pin = installation["authoringPin"] if installation else None
        command = args.command
        result = _execute(args)
        if installation:
            result["agentSDK"] = installation
        complete = result.get("status") not in ("refused", "insufficient")
        result.update(command=command, ok=complete)
        output = json.dumps(result, allow_nan=False, separators=(",", ":"))
        code = 0 if complete else 3
    except (ValueError, OSError, LookupError, TypeError, AttributeError, RecursionError, ArithmeticError) as exc:
        details = getattr(exc, "diagnostic", {})
        fallback = str(exc) if type(exc) is ValueError and re.fullmatch("[a-z_]+", str(exc)) else "invalid_input"
        info = dict(code=getattr(exc, "code", details.get("code", fallback)),
                    message=str(exc), path=getattr(exc, "path", details.get("path", getattr(exc, "filename", None))))
        for key in ("operation", "paths", "offset", "file", "reasons"):
            if getattr(exc, key, None) is not None:
                info[key] = getattr(exc, key)
        output = json.dumps(dict(ok=False, command=command, error=info), default=str)
        code = 2
    print(output)
    return code


if __name__ == "__main__":
    raise SystemExit(main())
