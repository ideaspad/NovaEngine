"""Recompute historical PLTRACE-03 queries from a pinned report and relocated preview builds.

This reader does not call a live command, replace a file identity or obtain an
edit grant. The historical source revision is used only inside the recording.
"""
import argparse
from hashlib import file_digest, sha256
import json
from pathlib import Path
import re
import stat
import sys


def need(ok, reason):
    if not ok:
        raise ValueError(reason)


def regular(path):
    info = path.lstat()
    need(not stat.S_ISLNK(info.st_mode) and not (
         getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT), "linked_path")
    if stat.S_ISDIR(info.st_mode):
        return False
    need(stat.S_ISREG(info.st_mode) and info.st_nlink == 1, "unexpected_file")
    return True


def folder(value):
    path = Path(value).absolute()
    need(not path.drive.startswith(("/", "\\")) and ".." not in path.parts, "invalid_path")
    for part in (*reversed(path.parents), path):
        need(not regular(part), "expected_directory")
    return path


def raw(path, pin):
    need(regular(path), "not_a_file")
    with path.open("rb") as file:
        data = file.read((8 << 20) + 1)
    need(0 < len(data) <= 8 << 20 and sha256(data).hexdigest() == pin, "wrong_pin:" + path.name)

    def unique(pairs):
        result = dict(pairs)
        need(len(result) == len(pairs), "duplicate_field")
        return result

    return json.loads(data.decode("utf-8"), object_pairs_hook=unique)


def install(root, pin):
    """Only import files of the independently pinned local Agent distribution."""
    sys.dont_write_bytecode = True
    manifest = raw(root / "agent-sdk.json", pin)
    need(manifest.keys() == {"schema", "files", "authoringPin", "editPin"} and
         manifest["schema"] == "nova.agent.sdk.v1", "agent_format")
    actual = {}
    pending = [root]
    while pending:
        directory = pending.pop()
        for path in directory.iterdir():
            if not regular(path):
                pending.append(path)
                continue
            with path.open("rb") as stream:
                actual[path.relative_to(root).as_posix()] = file_digest(stream, "sha256").hexdigest()
    required = {"tools/qa_cli/" + name + ".py" for name in
                ("agent_frames", "agent_outcome", "agent_project", "agent_protocol", "agent_desktop")}
    need(actual == manifest["files"] | {"agent-sdk.json": pin} and required <= actual.keys(), "agent_inventory")
    sys.path[:0] = [str(root / "tools" / name) for name in ("qa_cli", "asset_baker", "binding_generator")]
    import agent_frames
    import agent_outcome
    import agent_project

    for module in (agent_frames, agent_outcome, agent_project):
        need(Path(module.__file__) == root / "tools/qa_cli" / (module.__name__ + ".py"), "wrong_agent")
    need(callable(getattr(agent_frames, "witness_digest", None)), "witness_verifier_required")
    return dict(schema=manifest["schema"], installPin=pin, authoringPin=manifest["authoringPin"],
                editPin=manifest["editPin"], fileCount=len(actual))


def index(report, apps, agent):
    import agent_project

    builds = {}
    for app in apps:
        manifest = app / "business/manifest.json"
        folder(manifest.parent)
        need(regular(manifest), "business_manifest_required")
        with manifest.open("rb") as stream:
            pin = file_digest(stream, "sha256").hexdigest()
        need(pin in report["manifests"].values() and pin not in builds, "unexpected_application")
        snap = agent_project.snapshot(app / "project")
        verified = agent_project.describe(snap, manifest_pin=pin)
        need(verified["sdkId"] == report["sdkId"] and
             any(key.lower() == verified["desktop"]["application"] and value == pin
                 for key, value in report["manifests"].items()) and
             verified["desktop"]["authoringId"] == agent["authoringPin"], "installation_mismatch")
        builds[pin] = (snap, verified)
    need(len(builds) == len(report["manifests"]), "missing_application")
    return builds


def same(left, right):
    return (json.dumps(left, sort_keys=True, allow_nan=False, separators=(",", ":")) ==
            json.dumps(right, sort_keys=True, allow_nan=False, separators=(",", ":")))


def evaluate(builds, clip, request, witness_pin):
    import agent_frames
    import agent_outcome
    import agent_project

    start = clip["start"]
    snap, local = builds[start["host"]["manifestSha256"]]
    # The only machine-bound value comes from the independently frozen clip.
    # Project contents, release, module, images and declarations are read back
    # at the receiver. Never inject this historical identity into a live API.
    history = dict(sdkId=local["sdkId"], buildId=local["buildId"], desktop=local["desktop"],
                   contentRevision=local["contentRevision"], sourceRevision=start["discovery"]["sourceRevision"])
    header = agent_frames.bind(history, clip)
    try:
        obs, events, query = agent_frames.convert(history, clip, request, witness_pin=witness_pin)
        agent_project.validate_instances(snap, obs["instances"])
        verdict = agent_outcome.trace(obs, query, events)
        verdict["sourceReceiptDigest"] = events.get("originalDigest")
    except agent_frames.Gap as gap:
        verdict = agent_outcome.trace(None, request, {})
        verdict["reason"] = str(gap)
    return header, verdict


def review(directory, expected, builds, agent, sessions, identities):
    import agent_protocol

    def read(name, **options):
        path = directory / (name + ".json")
        need(regular(path), "not_a_file")
        pin = expected[name + "Pin"]
        need(agent_protocol.digest(pin), "pin_required")
        return agent_protocol.read_json(path, pin=pin, **options)[0]

    clip = read("capture")
    request = read("request", limit=agent_protocol.MAX_REQUEST, exact=True)
    response = read("response")
    # Only the externally pinned report carries the independent observer input.
    # A re-hashed clip, a request field or a response can never issue the pin.
    need("witnessPin" in expected and (expected["witnessPin"] is None or
         agent_protocol.digest(expected["witnessPin"])), "missing_witness_input")
    witness_pin = expected["witnessPin"]
    header, verdict = evaluate(builds, clip, request, witness_pin)
    start = clip["start"]
    origin = dict(application=start["application"], version=start["version"],
                  **{k: header[k] for k in (*agent_protocol.IDENTITY, *agent_protocol.VERSIONS)})
    session = header["session"]
    need(session in sessions and same(sessions[session]["pid"], header["runtimeId"])
         and same(identities.setdefault(session, origin), origin), "wrong_session")
    original = dict(verdict, command="trace", ok=verdict["status"] != "insufficient", agentSDK=agent,
                    hostBound=True, manifestPinned=True, manifestPin=header["buildId"],
                    moduleSha256=header["host"]["moduleSha256"], origin=origin, witnessPin=witness_pin)
    for field in ("capture", "observation", "events"):
        original[field + "Pin"] = expected["capturePin"]
        original[field + "Pinned"] = True
    need(same(response, original), "changed_verdict:" + directory.name)
    need(same(request["seq"], expected["seq"]) and request["command"] == expected["command"]
         and expected["request"] == verdict.get("business", {}).get("requestId")
         and expected["witnessSha256"] == verdict.get("witnessSha256")
         and expected["session"] == header["session"] and expected["status"] == verdict["status"]
         and expected["reason"] == verdict["reason"], "wrong_result")
    return dict(session=header["session"], seq=verdict["seq"], status=verdict["status"], reason=verdict["reason"],
                witnessPin=witness_pin,
                sourceReceiptDigest=verdict.get("sourceReceiptDigest"), witnessSha256=verdict.get("witnessSha256"))


def verify(args):
    root = folder(args.run)
    report = raw(root / "report.json", args.pin)
    need(report["schema"] == "nova.play.trace-a.v1" and report["ok"] is True and
         report["installPin"] == args.install_pin and report["queries"], "wrong_report")
    agent = install(folder(args.agent), args.install_pin)
    builds = index(report, [folder(v) for v in args.app], agent)
    sessions = {item["session"]: item for item in report["sessions"].values()}
    need(len(sessions) == len(report["sessions"]), "duplicate_session")
    rows, identities = {}, {}
    for name, record in report["queries"].items():
        need(re.fullmatch("[a-zA-Z0-9][a-zA-Z0-9_-]{0,127}", name), "invalid_query_name")
        rows[name] = review(folder(root / name), record, builds, agent, sessions, identities)
    counts = {state: sum(row["status"] == state for row in rows.values())
              for state in ("occurred", "not_occurred", "insufficient")}
    need(same(counts, report["results"]) and sum(counts.values()) == len(rows), "result_counts")
    return dict(ok=True, archived=True, hostBound=False, replay=False, captureEligible=False,
                reportPin=args.pin, installPin=args.install_pin, results=counts, queries=rows)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, allow_abbrev=False)
    for name in ("run", "pin", "agent", "install-pin"):
        parser.add_argument("--" + name, required=True)
    parser.add_argument("--app", action="append", required=True)
    try:
        result = verify(parser.parse_args())
    except (ValueError, TypeError, AttributeError, OSError, ImportError, LookupError, ArithmeticError, RecursionError) as exc:
        print(json.dumps(dict(ok=False, replay=False, hostBound=False, reason=str(exc))))
        raise SystemExit(2)
    print(json.dumps(result, sort_keys=True, ensure_ascii=False, allow_nan=False))
